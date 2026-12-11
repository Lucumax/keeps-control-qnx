/* Operator page: loads a run, plays it as a sample stream, draws it, fills the panels, and keeps
 * the per-frame log that the T17 check reads (window.__frameLog).
 *
 * Stream model. A run is delivered like a live stream: at stream time tp, every commit sample with
 * t <= tp has arrived. The arm is posed from the last arrived sample and nothing else. "Pause stream"
 * stops delivery while the clock keeps running; once the last sample is older than 2 commit intervals
 * the arm greys and the age is shown. */
(function () {
  'use strict';
  var KC = window.KC;
  function $(id) { return document.getElementById(id); }
  var qs = new URLSearchParams(location.search);
  /* Film mode: events only, no numbers on screen (docs/briefs/V1_FILM_VIEW.md). ON by default however the page opens (no
   * parameters, ?run=, ?ring=, ?live=); only ?film=0 turns it off and shows the replay Details. */
  var FILM = qs.get('film') !== '0';
  if (FILM) document.documentElement.classList.add('film');
  var LABEL_HOST = 'HOST SIMULATION replay \u00b7 not QNX \u00b7 not timing evidence';
  var LABEL_UNKNOWN = 'Replay of a recorded run \u00b7 source not stated';
  var CALLOUT_FILM_S = 3;
  /* Film mode puts no digit on screen: text that comes from data (work order, injected line, plan label, waypoint names)
   * is shown without its digits. A name that is nothing but digits and punctuation is hidden. */
  function noDigits(x) {
    return String(x == null ? '' : x).replace(/\p{Nd}+/gu, '').replace(/\(\s*\)/g, '').replace(/[_\-]+(?=\s|$)/g, '').replace(/(^|\s)[_\-]+/g, '$1').replace(/\s{2,}/g, ' ').replace(/\s+([:;,.!?])/g, '$1').replace(/^[\s_\-:#,;]+|[\s_\-:#,;]+$/g, '');
  }
  function ft(x) { return FILM ? noDigits(x) : String(x == null ? '' : x); }

  var S = {
    run: null, scene: null, name: '',
    tp: 0, deliverT: -1, cur: -1,
    playing: qs.get('autoplay') !== '0', speed: parseFloat(qs.get('speed') || '1') || 1,
    streamPaused: false, last: 0, frame: 0, ended: false, dragging: false,
    live: null, lastArrival: 0, shown: {}, rendererKind: '3d', pairRun: null
  };
  var TMAX_MS = 1200;
  window.__frameLog = [];
  var FRAME_CAP = 200000;

  /* ---------------------------------------------------------------- helpers */
  function setText(el, v) { if (el.textContent !== v) el.textContent = v; }
  function setHidden(el, hidden) { if (el.hidden !== hidden) el.hidden = hidden; }
  function fmt(x, d) { return x.toFixed(d); }
  function posPct(ms) { return 100 * Math.sqrt(Math.max(0, Math.min(ms, TMAX_MS)) / TMAX_MS); }

  /* ---------------------------------------------------------------- renderer */
  function makeScene(kind) {
    var vp = $('viewport');
    while (vp.firstChild) vp.removeChild(vp.firstChild);
    var sc = null;
    if (kind !== '2d' && window.THREE) {
      try { sc = new KC.Scene3D(vp, { preserve: qs.get('preserve') === '1' }); } catch (e) { sc = null; }
      if (sc && !sc.ready) sc = null;
    }
    if (!sc) {
      while (vp.firstChild) vp.removeChild(vp.firstChild);
      sc = new KC.Scene2D(vp);
      S.rendererKind = '2d';
      setHidden($('renderer-note'), false);
    } else {
      S.rendererKind = '3d';
      setHidden($('renderer-note'), true);
      sc.renderer.domElement.addEventListener('webglcontextlost', function (ev) {
        ev.preventDefault();
        var run = S.run;
        S.scene = makeScene('2d');
        if (run) { S.scene.setRun(run); rebuildTo(S.deliverT); }
      });
    }
    return sc;
  }

  /* ---------------------------------------------------------------- loading */
  /* Embedded runs: 'hostsim-<cell>' (results/hostsim copy, HOST SIMULATION) and 'fixture-<cell>'
   * (synthetic VIEW FIXTURE). A bare name such as ?run=kill means the host-sim run when present. */
  function registry() {
    var r = {}, hs = window.KC_HOSTSIM || {}, fx = window.KC_FIXTURES || {};
    Object.keys(hs).sort().forEach(function (k) { r['hostsim-' + k] = hs[k]; });
    Object.keys(fx).sort().forEach(function (k) { r['fixture-' + k] = fx[k]; });
    return r;
  }
  function resolveName(n) {
    var r = registry();
    if (r[n]) return n;
    if (r['hostsim-' + n]) return 'hostsim-' + n;
    if (r['fixture-' + n]) return 'fixture-' + n;
    return null;
  }
  function loadFixture(name) {
    var key = resolveName(name), fx = key && registry()[key];
    if (!fx) return false;
    var parsed = KC.ring.parseRing(KC.ring.b64ToBytes(fx.ring_b64));
    setRun(new KC.Run(parsed, fx.check), key);
    return true;
  }

  function setRun(run, name) {
    if (S.live && !run.live) { S.live.close(); S.live = null; }
    S.run = run; S.name = name || run.header.runId;
    S.tp = 0; S.deliverT = -1; S.cur = -1; S.ended = false; S.shown = {}; S.ghostIdx = -2;
    S.scene.setRun(run);
    window.__frameLog.length = 0;
    buildTimeline(run);
    buildSteps(run);
    renderStaticText(run);
    if (S.split) setSplit(true);
    setHidden($('btn-split'), !canSplit());
    var seek = $('seek');
    seek.max = String(Math.max(0.1, run.duration()));
    seek.disabled = !!run.live;
    $('app').setAttribute('data-hook-ready', '1');
    $('app').setAttribute('data-run', run.header.runId);
    var t = parseFloat(qs.get('t'));
    if (!isNaN(t)) { seekTo(t); S.playing = qs.get('paused') === '1' ? false : S.playing; }
    if (qs.get('paused') === '1') S.playing = false;
    syncPlayButton();
  }

  /* One source label per run, used in the header and the footer. Only a live guest stream (or a ring the
   * guest wrote, header flag TARGET) may say QNX 8.0; any replay of view/fixtures or view/hostsim says HOST SIMULATION. */
  function isHostish(run) {
    return !!(run.isHostSim || run.isFixture || /^(HOST SIMULATION|VIEW FIXTURE)/.test(run.header.label || ''));
  }
  /* "bounded build" / "shared build" from the ring header byte or the stream header, else from those words in the header label. */
  function buildName(run) {
    var b = run.header.build;
    if (b === 1) return 'bounded build';
    if (b === 2) return 'shared build';
    var m = /\b(bounded|shared)\b/i.exec(run.header.label || '');
    return m ? m[1].toLowerCase() + ' build' : '';
  }
  /* The one source line of a take. What is on screen decides it: a slowed replay of the buffered live take is a replay,
   * never "Live". The same text goes in the footer (film) or the header badge and footer (replay mode). */
  function sourceLabel(run) {
    if (isHostish(run)) return LABEL_HOST;
    var bn = buildName(run), tail = (bn ? ' \u00b7 ' + bn : '') + ' \u00b7 simulated arm';
    if (run.live) return (S.slowed ? 'Replay of the live QNX 8.0 guest take \u00b7 slowed' : 'Live from the QNX 8.0 guest on QEMU') + tail;
    if (run.header.flags != null && (run.header.flags & 0x80)) return 'Replay of a recorded QNX 8.0 guest run' + tail;
    return LABEL_UNKNOWN;
  }
  function applySource(run) {
    var label = sourceLabel(run);
    if (label === S.source) return;
    S.source = label;
    var host = isHostish(run);
    var badge = $('badge');
    setText(badge, label);
    var bc = 'badge ' + (host ? 'host' : 'live'); if (badge.className !== bc) badge.className = bc;
    setText($('foot-label'), label);
    var fl = $('foot-label'), fc = 'src-label ' + (host ? 'host' : 'live'); if (fl.className !== fc) fl.className = fc;
  }
  /* SCRIPTED unless the plan record or the stream header says a recorded model plan. */
  function planSource(run) {
    var plan = run.check && run.check.plan, v = (plan && plan.source) || run.planSource || '';
    return /recorded/i.test(v) ? 'recorded model input' : 'SCRIPTED';
  }
  function cleanPlanLabel(l) { return String(l || '').replace(/\s*VIEW FIXTURE\.?/g, '').trim(); }

  function renderStaticText(run) {
    var h = run.header, plan = run.check && run.check.plan;
    setText($('runid'), 'run ' + h.runId);
    var host = isHostish(run);
    S.source = null; applySource(run);
    /* Footer: one source line (applySource) then the disclosures; a live guest stream gets the spec section 9 strip. */
    var recorded = planSource(run) !== 'SCRIPTED';
    var liveFoot = run.live && !host;
    setText($('foot-src'), liveFoot ? (recorded ? 'recorded model plan' : 'scripted plan') : 'plan: ' + planSource(run));
    setText($('plan-h'), run.live && !host ? (recorded ? 'Plan (recorded model input)' : 'Scripted plan') : 'Plan');
    setText($('details-sum'), 'Details \u00b7 ' + (host ? 'HOST SIMULATION' : 'recorded run'));
    renderCheckPanel(run);
    var hasProse = !!(plan && (ft(plan.work_order) || ft(plan.injected_line)));
    setHidden($('panel-order'), run.live && FILM ? !hasProse : (!plan && !run.livePlan));
    if (plan) {
      setText($('order-text'), ft(plan.work_order));
      setText($('inject-text'), ft(plan.injected_line));
      setHidden($('inject'), !ft(plan.injected_line));
      setText($('plan-src'), ft(cleanPlanLabel(plan.label)));
      setHidden($('panel-plan'), false);
    } else if (!run.livePlan) {
      setText($('order-text'), 'No plan record with this run.');
      setHidden($('inject'), true);
      setText($('plan-src'), '');
      setHidden($('panel-plan'), true);
    }
    document.documentElement.classList.toggle('livefilm', FILM && !!run.live);
    setHidden($('btn-slow'), !(run.live || FILM));
    setHidden($('btn-slowest'), !(run.live || FILM));
    $('app').classList.toggle('noside', $('panel-order').hidden && $('panel-plan').hidden);
  }

  /* The q3 "make check" panel: read from the checker JSON that sits next to a host-sim ring.
   * Fixtures have no checker run, so no panel. "0 missed" is its own line and appears only when
   * the JSON says zero_missed_claim. */
  function renderCheckPanel(run) {
    var ck = run.check, panel = $('panel-check');
    var show = !!(ck && run.isHostSim && ck.ids && typeof ck.ids.k === 'number');
    setHidden(panel, !show);
    if (!show) return;
    var P = ck.period_ms, N = ck.releases, ids = ck.ids, lines = ck.lines || [], pass = 0;
    lines.forEach(function (l) { if (l.pass) pass++; });
    var esc = function (x) { return String(x).replace(/&/g, '&amp;').replace(/</g, '&lt;'); };
    var fault = ck.fault && ck.fault !== 'none' ? ck.fault : null;
    var h = [];
    h.push('<span class="ok">$</span> make check');
    h.push('<span class="dim">host/check.py results/hostsim/' + esc(ck.cell || '') + '.ring</span>');
    h.push('<span class="warn">' + esc(ck.file_label || 'HOST SIMULATION') + '</span>');
    h.push('');
    h.push('run ID ' + esc(ck.run_id));
    h.push('build ' + esc(ck.build || '?') + ', fault ' + esc(ck.fault || 'none'));
    h.push('<span class="hl">missed releases ' + ids.k + ' of ' + N + '</span>');
    if (ck.zero_missed_claim === true) h.push('0 missed');
    h.push('late commits ' + ids.late + ', duplicate ' + ids.duplicate + ', dropped ' + ids.dropped);
    h.push('max lateness ' + ids.max_lateness_ms.toFixed(2) + ' ms (' + (ids.max_lateness_ms / P).toFixed(3) + ' P, P = ' + P + ' ms)');
    if (ck.clearance && ck.clearance.min_clearance_m != null) h.push('min clearance ' + ck.clearance.min_clearance_m.toFixed(3) + ' m, outside envelope ' + ck.clearance.outside_envelope);
    var fa = ck.fault_analysis || {};
    if (fa.restart_ms != null) h.push('restart ' + (fa.restart_ms / 1000).toFixed(3) + ' s from observed fault');
    h.push('');
    h.push('result <span class="' + (ck.result === 'PASS' ? 'ok' : 'bad') + '">' + esc(ck.result) + '</span> (' + pass + ' of ' + lines.length + ' lines)');
    h.push('<span class="dim">per-trial: one ' + esc(fault || 'control') + ' trial, ' + (ids.k === 0 ? '0 of 1' : 'k = ' + ids.k) + ' missed a release.\nOne trial gives no bound; the 20-trial matrix has not been run.</span>');
    if (ck.sha256) h.push('<span class="dim">ring sha256 ' + esc(ck.sha256.slice(0, 16)) + '...</span>');
    $('check-term').innerHTML = h.join('\n');
    setText($('check-tag'), 'HOST SIMULATION');
  }

  function buildSteps(run) {
    var ol = $('steps'), plan = run.check && run.check.plan;
    ol.textContent = '';
    if (!plan) { if (run.livePlan) showLivePlan(run.livePlan); return; }
    plan.steps.forEach(function (s) {
      var li = document.createElement('li');
      li.dataset.n = s.n;
      li.innerHTML = '<span class="n"></span><span class="t"></span>';
      li.querySelector('.n').textContent = FILM ? '' : s.n;
      li.querySelector('.t').textContent = ft(s.text);
      if (FILM && !ft(s.text)) li.hidden = true;
      var st = document.createElement('span'); st.className = 'st'; li.querySelector('.t').appendChild(st);
      ol.appendChild(li);
    });
  }

  function updateSteps(run, dT) {
    var plan = run.check && run.check.plan;
    if (!plan) return;
    var lis = $('steps').children;
    plan.steps.forEach(function (s, i) {
      var li = lis[i], cls = dT >= s.t ? s.status : '';
      if (li.className !== cls) {
        li.className = cls;
        var stEl = li.querySelector('.st');
        stEl.textContent = cls === 'accepted' ? '\u2713' : cls === 'rejected' ? (FILM ? 'rejected' : 'rejected ' + (s.reason || '')) : '';
        if (cls === 'accepted') stEl.setAttribute('aria-label', 'accepted'); else stEl.removeAttribute('aria-label');
      }
    });
  }

  /* ---------------------------------------------------------------- timeline */
  function buildTimeline(run) {
    var body = $('tl-body'), leg = $('tl-legend'), tl = run.timeline();
    body.textContent = ''; leg.textContent = ''; body.classList.remove('two');
    S.tl = tl;
    setText($('tl-title'), run.isFixture ? "Timeline from the fixture's event times" : 'Timeline from the checker result');
    if (!tl) {
      var d = document.createElement('div'); d.className = 'tl-none';
      d.textContent = run.check ? 'No fault in this run, so there is nothing to time.' : 'No checker result loaded, so no timeline.';
      body.appendChild(d); body.style.height = 'auto';
      setText($('tl-note'), '');
      return;
    }
    body.style.height = '';
    var track = document.createElement('div'); track.className = 'tl-track'; body.appendChild(track);
    var fill = document.createElement('div'); fill.className = 'tl-fill'; fill.id = 'tl-fill'; body.appendChild(fill);
    var prevPos = -100, rowB = false, anyB = false;
    tl.points.forEach(function (p, i) {
      var m = document.createElement('div');
      var pos = posPct(p.ms);
      // labels closer than 14 percent of the axis alternate between two rows so they never overlap
      rowB = i > 0 && pos - prevPos < 14 ? !rowB : false;
      prevPos = pos; if (rowB) anyB = true;
      m.className = 'tl-mark' + (i === 0 ? ' first' : '') + (i === tl.points.length - 1 ? ' last' : '') + (rowB ? ' rowb' : '');
      m.style.left = posPct(p.ms) + '%';
      m.innerHTML = '<div class="lab"><b></b><span></span></div><div class="dot"></div>';
      m.querySelector('b').textContent = Math.round(p.ms) + ' ms';
      m.querySelector('span').textContent = p.label;
      body.appendChild(m); p.el = m;
      var li = document.createElement('li');
      li.innerHTML = '<b></b> '; li.querySelector('b').textContent = Math.round(p.ms) + ' ms';
      li.appendChild(document.createTextNode(p.label)); leg.appendChild(li);
    });
    body.classList.toggle('two', anyB);
    tl.ticks = [];
    [{ ms: tl.points[1].line, label: Math.round(tl.points[1].line) + ' ms', pair: 1 },
     { ms: tl.points[2].line, label: Math.round(tl.points[2].line) + ' ms', pair: 2 },
     { ms: tl.points[3].line, label: (tl.points[3].line / 1000).toFixed(1) + ' s', pair: 3 }].forEach(function (t) {
      var e = document.createElement('div'); e.className = 'tl-tick'; e.style.left = posPct(t.ms) + '%';
      e.innerHTML = '<i></i><span></span>'; e.querySelector('span').textContent = t.label;
      e.title = 'pass line';
      body.appendChild(e); t.el = e; tl.ticks.push(t);
    });
    setText($('tl-note'), (run.isFixture ? 'synthetic times; ' : '') + 'axis: square-root scale, 0 to 1.2 s; ticks are the pass lines (SPEC section 7)');
  }

  function updateTimeline(dT, faultT) {
    var tl = S.tl;
    if (!tl || faultT == null) { if (tl) resetTimeline(); return; }
    var el = (dT - faultT) * 1000;
    $('tl-fill').style.width = posPct(Math.max(0, el)) + '%';
    tl.points.forEach(function (p, i) {
      var reached = el >= p.ms - 1e-6;
      if (p.el.classList.contains('reached') !== reached) p.el.classList.toggle('reached', reached);
    });
    tl.ticks.forEach(function (t) {
      var p = tl.points[t.pair], reached = el >= p.ms - 1e-6;
      var cls = 'tl-tick' + (reached ? (p.ms <= t.ms ? ' met' : ' over') : '');
      if (t.el.className !== cls) t.el.className = cls;
    });
  }
  function resetTimeline() {
    var tl = S.tl; if (!tl) return;
    $('tl-fill').style.width = '0';
    tl.points.forEach(function (p) { p.el.classList.remove('reached'); });
    tl.ticks.forEach(function (t) { t.el.className = 'tl-tick'; });
  }

  /* ---------------------------------------------------------------- stream delivery */
  function advanceTo(x) {
    var run = S.run, cs = run.commits;
    while (S.cur + 1 < cs.length && cs[S.cur + 1].t <= x) {
      S.cur++;
      var c = cs[S.cur];
      S.scene.pushTrail(c.tip[0], c.tip[1], c.mode);
    }
    S.deliverT = x;
  }
  function rebuildTo(x) {
    S.scene.resetTrail();
    S.cur = -1; S.deliverT = -1;
    advanceTo(Math.max(0, x));
  }
  function seekTo(t) {
    var run = S.run; if (!run) return;
    t = Math.max(0, Math.min(t, run.duration()));
    S.tp = t; S.ended = false;
    rebuildTo(t);
  }

  /* ---------------------------------------------------------------- per-frame update */
  function evAt(code, dT) {
    var ev = S.run.events;
    for (var i = 0; i < ev.length; i++) if (ev[i].code === code && ev[i].t <= dT) return ev[i];
    return null;
  }

  /** The LATEST event of this code delivered so far (evAt returns the first): the generation chip shows the newest fence (Q4 item C). */
  function evLastAt(code, dT) {
    var ev = S.run.events, last = null;
    for (var i = 0; i < ev.length; i++) if (ev[i].code === code && ev[i].t <= dT && (!last || ev[i].t >= last.t)) last = ev[i];
    return last;
  }

  /** Live stream header carries the plan (name and steps): show it when no checker plan record exists. */
  function showLivePlan(pl) {
    if (!pl || !pl.steps) return;
    if (S.run) S.run.livePlan = pl;
    var ol = $('steps');
    ol.textContent = '';
    pl.steps.forEach(function (st, i) {
      if (FILM && !noDigits(st.name)) return;   // a name that is only digits is hidden
      var li = document.createElement('li');
      li.innerHTML = '<span class="n"></span><span class="t"></span>';
      li.querySelector('.n').textContent = FILM ? '' : String(i + 1);
      li.querySelector('.t').textContent = FILM ? noDigits(st.name) :
        st.name + (st.th ? ' (th1 ' + (st.th[0] * 180 / Math.PI).toFixed(1) + ' deg, th2 ' + (st.th[1] * 180 / Math.PI).toFixed(1) + ' deg)' : '') +
        (st.dur_s ? ', ' + st.dur_s + ' s' : '');
      ol.appendChild(li);
    });
    setText($('order-text'), FILM ? 'Plan: ' + (noDigits(pl.name) || 'unnamed') + ' (from the stream header)' :
      'Plan: ' + (pl.name || 'unnamed') + ', ' + pl.steps.length + ' steps (from the stream header)');
    setText($('plan-src'), 'plan sent by the guest in the stream header');
    /* The guest streams no work-order prose, injected line or rejection: in film mode the order panel stays hidden
     * unless a checker/plan record that really contains them arrives (renderStaticText shows it then). */
    var cp = S.run && S.run.check && S.run.check.plan;
    var hasProse = !!(cp && (ft(cp.work_order) || ft(cp.injected_line)));
    setHidden($('panel-order'), FILM && !hasProse);
    setHidden($('panel-plan'), false);
    $('app').classList.remove('noside');
  }

  /* ---------------------------------------------------------------- status (arm state, planner state, event labels) */
  /* Headline: driven by the arm's commit mode only. RUN before any fault is "Moving"; BRAKE "Braking"; HOLD "Holding";
   * the first RUN commit after the hold is "Motion resumed" until the pick completes or 4 s of stream time pass.
   * A silent stream is "Signal lost" (not "Holding"): the arm is greyed by the scene. */
  function headlineFor(run, cur, stale, recovered) {
    if (!cur) return 'Waiting';
    if (stale) return 'Signal lost';
    if (cur.mode === 1) return 'Braking';
    if (cur.mode === 2) return 'Holding';
    if (recovered) {
      var rc = run.commits[run.recoveryIdx];
      var done = (cur.t - rc.t) >= 4 || (cur.blk === 2 && rc.blk !== 2);
      if (!done) return 'Motion resumed';
    }
    return 'Moving';
  }
  /* Planner line, straight from the ring events: lost from the observed fault, "restarting" from the RESPAWN event,
   * "Fresh planner ready" with the resume. Nothing is held on screen after its state has passed; the four event labels
   * (litEvents) are the history. */
  function plannerFor(run, cur, stale, fault, respawn, recovered, headline) {
    if (!cur) return '';
    if (stale && (!fault || recovered)) return 'Planner status unknown';   // an observed kill is still known while the position signal is lost
    if (!fault) return 'Planner running';
    if (recovered) return headline === 'Motion resumed' ? 'Fresh planner ready' : 'Planner running';
    return respawn ? 'Planner restarting' : 'Planner lost';
  }
  var EV_KEYS = ['killed', 'braking', 'holding', 'resumed'];
  var EV_TEXT = { killed: 'Planner killed', braking: 'Braking', holding: 'Holding', resumed: 'Motion resumed' };
  /* Only an OBSERVED planner fault lights anything: FAULT_OBS (code 2) with fault type 1 (kill) or 2 (hang). */
  function plannerFault(fault) { return fault && (fault.a === 1 || fault.a === 2) ? fault : null; }
  function killedText(run, pf) { var type = pf ? pf.a : run.header.fault; return type === 2 ? 'Planner hung' : 'Planner killed'; }
  function litEvents(run, fault, recovered) {
    var lit = [];
    if (!fault) return lit;
    var b = run.firstModeAfter(1, fault.t), h = run.firstModeAfter(2, fault.t);
    lit.push('killed');
    if (b >= 0 && b <= S.cur) lit.push('braking');
    if (h >= 0 && h <= S.cur) lit.push('holding');
    if (recovered) lit.push('resumed');
    return lit;
  }

  function update(now) {
    var run = S.run, sc = S.scene;
    var dt = Math.min(0.1, Math.max(0, (now - S.last) / 1000));
    S.last = now;
    if (!run) { sc.render(); return; }
    var dur = run.duration(), endT = run.endT();
    if (run.live && !S.slowed) {
      if (run.commits.length) {
        S.tp = run.commits[run.commits.length - 1].t + (now - S.lastArrival) / 1000;
        if (!S.streamPaused) advanceTo(run.commits[run.commits.length - 1].t);
      }
    } else {
      if (S.playing && !S.ended) {
        S.tp += dt * (S.slowed ? 1 / S.slowDiv : S.speed);
        if (S.slowed && S.tp >= endT) { setSlowed(false); if (!run.live) { S.tp = endT; S.ended = true; S.playing = false; syncPlayButton(); } }
        else if (!S.streamPaused && S.tp >= dur) { S.tp = dur; S.ended = true; S.playing = false; syncPlayButton(); }
        if (S.streamPaused) S.tp = Math.min(S.tp, dur + 30);
      }
      if (!S.streamPaused) advanceTo(S.tp);
    }
    var cur = S.cur >= 0 ? run.commits[S.cur] : null;
    var P = run.header.periodS;
    var ageMs = cur ? Math.max(0, (S.tp - cur.t) * 1000) : null;
    /* Live: "Signal lost" only after max(3 x period, 3 x stale_ms) without an advancing sample (the live header carries the
     * TELEMETRY period, 10 Hz, so normal jitter must not flicker it). Replay: 2 commit intervals. A slowed replay has no signal to lose. */
    var staleLimitMs = run.live ? Math.max(3 * P * 1000, 3 * (run.header.staleMs || 100)) : 2 * P * 1000;
    var stale = !!cur && !S.slowed && ageMs > staleLimitMs + 1e-9;
    var dT = S.deliverT;

    // events and derived status
    /* Live: every event line counts as soon as it has arrived, whether or not a newer position sample follows (the shared
     * build can report the kill after its last position). Replays and slowed replays deliver events by stream time. */
    var evT = run.live && !S.slowed ? Infinity : dT;
    var fault = evAt(2, evT), pf = plannerFault(fault), respawn = evAt(6, evT), alerted = !!evAt(5, evT);
    var recovered = !!(pf && run.recoveryIdx >= 0 && S.cur >= run.recoveryIdx);
    var mode = cur ? cur.mode : 0;
    var headline = headlineFor(run, cur, stale, recovered);
    var planner = plannerFor(run, cur, stale, pf, respawn, recovered, headline);
    var showState = headline;

    // arm and scene
    if (cur) {
      sc.setPose({ th1: cur.th[0], th2: cur.th[1] });
    }
    if (sc.arm) sc.arm.visible = !!cur;
    if (sc.part) sc.part.visible = !!cur;
    sc.setLook({ mode: mode, stale: stale, blk: cur ? cur.blk : 0 }, dt);
    var plan = run.check && run.check.plan, rej = plan && plan.reject;
    var showRej = !!(rej && dT >= rej.t);
    sc.showReject(showRej);
    // pose at the observed fault, drawn from the last delivered sample at or before t_f
    if (sc.setFaultGhost) {
      if (fault) {
        var gi = Math.min(S.cur, run.lastAtOrBefore(fault.t));
        if (gi !== S.ghostIdx) { S.ghostIdx = gi; var gc = run.commits[gi]; sc.setFaultGhost(gc ? [gc.th[0], gc.th[1]] : null); }
      } else if (S.ghostIdx !== -1) { S.ghostIdx = -1; sc.setFaultGhost(null); }
    }
    sc.render();

    // frame log: what was drawn (read back from the scene graph), and which sample drove it
    if (cur && window.__frameLog.length < FRAME_CAP) {
      var a = sc.getDrawnAngles();
      window.__frameLog.push({ f: S.frame, wall: Math.round(now * 100) / 100, tp: S.tp, sample: S.cur, id: cur.id,
        th1: a[0], th2: a[1], stale: stale, ageMs: ageMs, mode: mode, renderer: S.rendererKind });
    }
    S.frame++;

    // panels
    var card = $('card-state');
    var dsKey = headline === 'Signal lost' ? 'stale' : headline.toLowerCase().replace(/\s+/g, '-');
    if (card.dataset.state !== dsKey) card.dataset.state = dsKey;
    setText($('state-val'), headline);
    var pl = $('planner');
    setText(pl, planner); setHidden(pl, !planner);
    var lit = litEvents(run, pf, recovered);
    var evEls = $('ev-list').children;
    var killedTxt = killedText(run, pf);
    setText(evEls[0].querySelector('span'), killedTxt);
    for (var ei = 0; ei < evEls.length; ei++) {
      var on = lit.indexOf(EV_KEYS[ei]) >= 0;
      if (evEls[ei].classList.contains('lit') !== on) evEls[ei].classList.toggle('lit', on);
    }
    if (S.split) {
      setText($('pane-tick'), cur ? String(cur.id) : '0');
      var chip = $('pane-chip'), ck2 = headline.toUpperCase();
      setText(chip, ck2); var cc = 'chip' + (stale ? ' stale' : (headline === 'Moving' || headline === 'Motion resumed' ? '' : ' hold')); if (chip.className !== cc) chip.className = cc;
    }

    var miss = $('miss-val'), sub = $('miss-sub'), mt, mclass = 'num', ms = '';
    var ck = run.check;
    if (run.isFixture) { mt = 'n/a (fixture)'; mclass = 'na'; ms = 'no checker was run on a fixture'; }
    else if (ck && ck.zero_missed_claim === true) { mt = '0 missed'; ms = 'checked offline: ' + (ck.ids && ck.ids.late === 0 ? '0 late' : ''); }
    else if (ck && ck.ids && typeof ck.ids.k === 'number') { mt = ck.ids.k + ' missed'; ms = 'checked offline, real count'; }
    else { mt = 'no checker result'; mclass = 'na'; ms = run.live ? 'live: provisional' : ''; }
    if (stale) ms = (ms ? ms + ' · ' : '') + 'provisional';
    setText(miss, mt); if (miss.className !== mclass) miss.className = mclass;
    setText(sub, ms);

    // generation chip, stopwatch and big number
    var gen = $('gen'), big = $('big');
    var tl = S.tl, restartS = tl ? tl.points[3].ms / 1000 : null;
    var fenceLast = evLastAt(4, dT);
    if (fault && fenceLast) {
      setHidden(gen, false); setText($('gen-n'), String(fenceLast.a));
    } else setHidden(gen, true);
    if (fault && !recovered) {
      setHidden(big, false); setText($('big-num'), fmt(Math.max(0, dT - fault.t), 2)); setText($('big-cap'), 'since the fault, restarting');
    } else if (fault && recovered) {
      var rs = restartS != null ? restartS : (run.commits[run.recoveryIdx].t - fault.t);
      setHidden(big, false); setText($('big-num'), fmt(rs, 2)); setText($('big-cap'), 'to first applied recovery');
    } else setHidden(big, true);

    var showBanner = !!pf && !recovered && !stale && (mode === 1 || mode === 2);
    setHidden($('banner'), !showBanner);
    if (showBanner) setText($('banner'), mode === 1 ? 'Planner lost. Arm braking.' : (alerted ? 'Planner lost. Arm holding. Cell supervisor alerted.' : 'Planner lost. Arm holding.'));
    applySource(run);
    var co = $('reject');
    var showCallout = showRej && (!FILM || dT < rej.t + CALLOUT_FILM_S);
    setHidden(co, !showCallout);
    setHidden($('stale'), !stale);
    setHidden($('lastpos'), !stale);
    if (stale) setText($('stale-age'), String(Math.round(ageMs)));

    updateSteps(run, dT);
    updateTimeline(dT, fault ? fault.t : null);
    positionOverlays(sc, showRej && showCallout);

    setText($('readout'), cur ? ('t ' + fmt(S.tp, 3) + ' s · sample #' + S.cur + ' (release ' + cur.id + ') · gen ' + cur.gen + ' · ' +
      ['RUN', 'BRAKE', 'HOLD'][mode] + ' · th1 ' + fmt(cur.th[0] * 180 / Math.PI, 1) + ' deg th2 ' + fmt(cur.th[1] * 180 / Math.PI, 1) +
      ' deg · age ' + fmt(ageMs, 1) + ' ms') : 'waiting for the first sample');
    if (!S.dragging) { var seek = $('seek'); if (!run.live && Math.abs(parseFloat(seek.value) - S.tp) > 0.004) seek.value = String(Math.min(S.tp, dur)); }
    setText($('time'), fmt(S.tp, 2) + ' s');

    window.__viewState = { tp: S.tp, deliverT: dT, cur: S.cur, stale: stale, ageMs: ageMs, state: showState, mode: mode,
      renderer: S.rendererKind, streamPaused: S.streamPaused, playing: S.playing, ended: S.ended, frames: S.frame,
      runId: run.header.runId, banner: !$('banner').hidden, reject: showRej, gen: fenceLast ? fenceLast.a : 1, recovered: recovered,
      slowed: !!S.slowed, headline: headline, planner: planner, events: lit.map(function (k) { return k === 'killed' ? killedTxt : EV_TEXT[k]; }), source: S.source || '', film: FILM };
  }

  function positionOverlays(sc, showRej) {
    var an = sc.anchors, ov = $('overlay'), W = ov.clientWidth, H = ov.clientHeight;
    function put(el, v, dy) {
      if (!v) { el.style.display = 'none'; return; }
      var p = sc.project(v);
      if (!p.visible) { el.style.display = 'none'; return; }
      el.style.display = '';
      el.style.left = Math.round(p.x) + 'px'; el.style.top = Math.round(p.y + (dy || 0)) + 'px';
    }
    put($('lbl-pick'), an.pick, 6);
    put($('lbl-place'), an.place, 6);
    put($('lbl-keep'), an.keepout, 8);
    var lead = $('leader'), ln = $('leader-line'), dot = $('leader-dot');
    var co = $('reject');
    if (showRej && sc.rejectAnchor && !co.hidden) {
      var p = sc.project(sc.rejectAnchor);
      var cw = co.offsetWidth, ch = co.offsetHeight;
      var narrow = W < 700, cx, cy, lx, ly;
      if (narrow) {   // phone: callout at the top edge, clear of the keep-out label under the box
        cx = Math.max(8 + cw / 2, Math.min(W - 8 - cw / 2, p.x)); cy = 8; lx = cx; ly = cy + ch;
      } else {
        /* Desktop: in the free space to the left of the keep-out box (its projected bounds), pointer line to the reject point;
         * if that space is too narrow, above the box instead. The callout never covers the box. */
        var kb = sc.keepoutScreen ? sc.keepoutScreen() : null, gap = 26;
        var left = kb ? kb.minX - gap - cw : p.x - cw - 30;
        cy = Math.max(64, p.y - ch / 2 - 40);
        if (kb && left < 8) { left = Math.max(8, Math.min(kb.minX, W - 8 - cw)); cy = Math.max(64, kb.minY - ch - 14); lx = left + cw / 2; ly = cy + ch; }
        else { lx = left + cw; ly = cy + ch / 2; }
        cx = left + cw / 2;
      }
      co.style.left = Math.round(cx - cw / 2) + 'px'; co.style.top = Math.round(cy) + 'px';
      lead.style.display = '';
      ln.setAttribute('x1', lx); ln.setAttribute('y1', ly); ln.setAttribute('x2', p.x); ln.setAttribute('y2', p.y);
      dot.setAttribute('cx', p.x); dot.setAttribute('cy', p.y);
    } else lead.style.display = 'none';
  }

  /* ---------------------------------------------------------------- controls */
  function syncPlayButton() {
    var b = $('btn-play');
    var t = S.ended ? 'Replay' : (S.playing ? 'Pause' : 'Play');
    setText(b, t); b.setAttribute('aria-pressed', S.playing ? 'true' : 'false');
  }
  /* Split view needs two REAL runs (the shared build and the bounded build). Until a second run is loaded
   * (S.pairRun) the button and the left pane stay hidden; there is never a placeholder pane. Never in film mode. */
  function canSplit() { return !FILM && !!S.pairRun && !!S.run; }
  /* Replay slowed: plays the buffered live take (or a ring replay in film mode) from its start at 1/div real time, 4 or 10, with a
   * persistent "Slowed down" tag (no factor: with a factor a viewer could derive durations from guest footage), so an edit can show the same take slowed and labelled. A live take ends at the
   * last buffered sample and returns to the live path; a ring replay ends there. */
  function setSlowed(on, div) {
    on = !!on && !!S.run && S.run.commits.length > 0;
    if (on) S.slowDiv = div || S.slowDiv || 4;
    S.slowed = on;
    setHidden($('slowed-tag'), !on);
    if (on) setText($('slowed-tag'), 'Slowed down');
    [['btn-slow', 4], ['btn-slowest', 10]].forEach(function (b) {
      var active = on && S.slowDiv === b[1];
      $(b[0]).setAttribute('aria-pressed', active ? 'true' : 'false');
      setText($(b[0]), b[1] === 4 ? (active ? 'Stop slowed replay' : 'Replay slowed') : (active ? 'Stop slowest replay' : 'Replay slowest'));
    });
    if (on) { S.streamPaused = false; seekTo(0); S.playing = true; S.ended = false; }
    else if (S.run && S.run.live) { S.ended = false; S.playing = true; }
    syncPlayButton();
  }
  function setSplit(on) {
    on = !!on && canSplit();
    S.split = on;
    $('app').classList.toggle('split', on);
    setHidden($('pane-left'), !on); setHidden($('pane-bar'), !on); setHidden($('split-cap'), !on);
    var b = $('btn-split');
    b.setAttribute('aria-pressed', on ? 'true' : 'false'); setText(b, on ? 'Single view' : 'Split view');
    if (S.run) setText($('pane-run'), 'run ' + S.run.header.runId);
    var bn = S.run && S.run.header.build === 2 ? 'Shared build' : 'Bounded build';
    setText($('pane-main-name'), bn);
    setTimeout(function () { if (S.scene) S.scene.resize(); }, 0);
  }

  function wire() {
    $('btn-split').addEventListener('click', function () { setSplit(!S.split); });
    $('btn-slow').addEventListener('click', function () { setSlowed(!(S.slowed && S.slowDiv === 4), 4); });
    $('btn-slowest').addEventListener('click', function () { setSlowed(!(S.slowed && S.slowDiv === 10), 10); });
    $('btn-play').addEventListener('click', function () {
      if (S.ended || (S.run && !S.playing && S.tp >= S.run.duration())) { seekTo(0); S.playing = true; S.ended = false; }
      else S.playing = !S.playing;
      syncPlayButton();
    });
    $('btn-restart').addEventListener('click', function () { seekTo(0); S.playing = true; S.ended = false; syncPlayButton(); });
    $('sel-speed').value = String(S.speed);
    $('sel-speed').addEventListener('change', function (e) { S.speed = parseFloat(e.target.value); });
    var seek = $('seek');
    seek.addEventListener('pointerdown', function () { S.dragging = true; });
    window.addEventListener('pointerup', function () { S.dragging = false; });
    seek.addEventListener('input', function () { S.streamPaused = false; $('btn-stream').setAttribute('aria-pressed', 'false'); seekTo(parseFloat(seek.value)); });
    $('btn-stream').addEventListener('click', function (e) {
      S.streamPaused = !S.streamPaused;
      e.target.setAttribute('aria-pressed', S.streamPaused ? 'true' : 'false');
      setText(e.target, S.streamPaused ? 'Resume stream' : 'Pause stream');
      if (S.streamPaused && !S.playing) { S.playing = true; syncPlayButton(); }
    });
    $('btn-cam').addEventListener('click', function (e) {
      var orbit = S.scene.mode !== 'orbit';
      S.scene.setOrbit(orbit);
      e.target.setAttribute('aria-pressed', orbit ? 'true' : 'false');
      setText(e.target, orbit ? 'Camera: orbit' : 'Camera: fixed');
    });
    $('btn-theme').addEventListener('click', function (e) {
      var light = document.documentElement.getAttribute('data-theme') !== 'light';
      document.documentElement.setAttribute('data-theme', light ? 'light' : 'dark');
      e.target.setAttribute('aria-pressed', light ? 'true' : 'false');
      setText(e.target, light ? 'Dark theme' : 'Light theme');
    });
    $('btn-export').addEventListener('click', function () {
      var blob = new Blob([JSON.stringify({ run_id: S.run ? S.run.header.runId : null, frames: window.__frameLog })], { type: 'application/json' });
      var a = document.createElement('a'); a.href = URL.createObjectURL(blob); a.download = 'frame-log-' + (S.run ? S.run.header.runId : 'none') + '.json';
      document.body.appendChild(a); a.click(); a.remove();
    });
    $('file').addEventListener('change', function (e) { openFiles(e.target.files); });
    var sel = $('sel-run');
    sel.addEventListener('change', function () { loadFixture(sel.value); if (S.split) setSplit(true); S.playing = true; syncPlayButton(); });
    window.addEventListener('keydown', function (e) {
      if (e.code === 'Space' && e.target === document.body) { e.preventDefault(); $('btn-play').click(); }
    });
    if (window.ResizeObserver) new ResizeObserver(function () { if (S.scene) S.scene.resize(); }).observe($('viewport'));
    window.addEventListener('resize', function () { if (S.scene) S.scene.resize(); });
  }

  function openFiles(files) {
    var ring = null, json = null, pending = 0;
    Array.prototype.forEach.call(files, function (f) {
      pending++;
      var r = new FileReader();
      r.onload = function () {
        if (/\.ring$/i.test(f.name)) ring = r.result; else json = JSON.parse(r.result);
        if (--pending === 0 && ring) { setRun(new KC.Run(KC.ring.parseRing(ring), json), f.name); S.playing = true; syncPlayButton(); }
      };
      if (/\.ring$/i.test(f.name)) r.readAsArrayBuffer(f); else r.readAsText(f);
    });
  }

  function startUrls(ringUrl, checkUrl) {
    Promise.all([fetch(ringUrl).then(function (r) { return r.arrayBuffer(); }),
                 checkUrl ? fetch(checkUrl).then(function (r) { return r.json(); }) : Promise.resolve(null)])
      .then(function (a) { setRun(new KC.Run(KC.ring.parseRing(a[0]), a[1]), ringUrl); })
      .catch(function (e) { setText($('readout'), 'could not load: ' + e.message); });
  }

  function startLive(url) {
    var run = null;
    S.live = KC.live.connect(url, {
      header: function (o) {
        run = new KC.Run({ header: KC.live.headerFrom(o), commits: [], events: [], missed: [] }, null);
        run.live = true; run.planSource = (o.plan && o.plan.source) || o.plan_source || '';
        setRun(run, 'live'); S.live = S.live || null; S.playing = true;
        showLivePlan(o.plan);
      },
      commit: function (o) {
        if (!run) return;
        /* Samples must ADVANCE (new id and later t). The guest's telemetry process can keep re-sending the last sample
         * after the controller dies; a repeat is not a new sample, so it neither moves the arm nor resets the silence clock. */
        var n = run.commits.length, lastC = n ? run.commits[n - 1] : null;
        if (lastC && (o.id === lastC.id || !(o.t > lastC.t))) return;
        run.pushCommit({ id: o.id, gen: o.gen, mode: o.mode, src: o.src, t: o.t, th: o.th, om: o.om || [0, 0], out: o.out || [0, 0] });
        S.lastArrival = performance.now();
      },
      event: function (o) { if (run) { run.events.push({ code: o.code, name: KC.ring.EVENT_NAMES[o.code] || '', t: o.t, a: o.a || 0, b: o.b || 0 }); run.findRecovery(); } },
      check: function (o) { if (run) { run.check = o; run.isFixture = !!o.fixture; run.isHostSim = /^HOST SIMULATION/.test(run.header.label); run.recoveryIdx = -1; run.findRecovery(); buildTimeline(run); buildSteps(run); renderStaticText(run); } },
      end: function () {},
      waiting: function (on) { setHidden($('live-status'), !on); },
      error: function (e) { setText($('readout'), 'live stream: ' + e.message); }
    });
  }

  /* ---------------------------------------------------------------- start */
  function populateRunList() {
    var sel = $('sel-run'), r = registry();
    Object.keys(r).forEach(function (k) {
      var o = document.createElement('option'); o.value = k;
      o.textContent = k.replace('hostsim-', 'host sim: ').replace('fixture-', 'fixture: '); sel.appendChild(o);
    });
    if (!sel.options.length) { var o = document.createElement('option'); o.textContent = '(none)'; sel.appendChild(o); sel.disabled = true; }
  }

  function start() {
    if (qs.get('theme') === 'light') { document.documentElement.setAttribute('data-theme', 'light'); setText($('btn-theme'), 'Dark theme'); $('btn-theme').setAttribute('aria-pressed', 'true'); }
    populateRunList();
    wire();
    S.scene = makeScene(qs.get('renderer') || '3d');
    if (qs.get('view') === 'split') setSplit(true); // ignored unless two real runs are loaded
    if (qs.get('orbit') === '1') { S.scene.setOrbit(true); setText($('btn-cam'), 'Camera: orbit'); $('btn-cam').setAttribute('aria-pressed', 'true'); }
    var live = qs.get('live'), ring = qs.get('ring');
    if (live) startLive(live);
    else if (ring) startUrls(ring, qs.get('check'));
    else {
      var rg = registry(), name = qs.get('run') || (rg['hostsim-kill'] ? 'hostsim-kill' : Object.keys(rg)[0]);
      if (name && loadFixture(name)) $('sel-run').value = resolveName(name);
      else setText($('readout'), 'No run loaded. Use "Open files".');
    }
    S.last = performance.now();
    (function loop(now) {
      try { update(now); } catch (e) { console.error(e); }
      requestAnimationFrame(loop);
    })(S.last);
    window.__view = {
      seek: function (t) { seekTo(t); },
      play: function () { S.playing = true; syncPlayButton(); },
      pause: function () { S.playing = false; syncPlayButton(); },
      setSpeed: function (x) { S.speed = x; },
      pauseStream: function (on) { S.streamPaused = !!on; },
      /* test hooks: put the stream clock at an exact value (stops free-running), no wall-clock race */
      setClock: function (t) { S.playing = false; S.tp = t; },
      setSplit: function (on) { setSplit(!!on); },
      replaySlowed: function (div) { setSlowed(div !== false && div !== 0, div === 10 ? 10 : 4); },
      state: function () { return window.__viewState; },
      scene: function () { return S.scene; }
    };
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start); else start();
})();
