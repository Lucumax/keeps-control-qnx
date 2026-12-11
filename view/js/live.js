/* Live mode stub: reads JSON lines from a local URL (the QNX guest stream, later).
 *   open view/index.html?live=http://127.0.0.1:8765/stream
 * The URL must be localhost; the page refuses anything else. One JSON object per line:
 *
 *   {"type":"header","run_id":"...","label":"...","period_ms":5,"stale_ms":100,
 *    "goal":[th1,th2],"scene":{"L1":0.4,"L2":0.3,"w":0.03,"box":[x0,y0,x1,y1],
 *    "jmin":[a,b],"jmax":[a,b],"aMax":6},                       first line (required)
 *    "build":"bounded"|"shared" (or 1|2, optional; else the words bounded/shared in label name the build),
 *    "plan":{"name":"builtin","steps":[{"name":"approach","th":[a,b],"dur_s":1.6}, ...]}}   optional: the plan the guest followed (Q4 item C)
 *   {"type":"commit","id":N,"t":seconds,"gen":1,"mode":0,"src":1,
 *    "th":[rad,rad],"om":[rad/s,rad/s],"out":[rad/s2,rad/s2]}   one per release; mode 0 RUN, 1 BRAKE, 2 HOLD
 *   {"type":"event","code":2,"t":seconds,"a":1,"b":0}           codes as docs/RING_FORMAT.md kind 1
 *   {"type":"check", ...}                                       optional checker JSON (see Q2 report)
 *
 * t is seconds on the guest clock, (stamp - t0) / cps, the same axis as a ring dump. Angles in radians.
 * The page marks a sample stale when no new line arrives for more than 2 commit intervals. If the connection fails or the
 * stream ends, the page tries again about once a second, so it can be opened before the guest run starts. */
(function () {
  'use strict';
  var KC = (window.KC = window.KC || {});

  function isLocal(url) {
    try {
      var u = new URL(url, location.href);
      return u.hostname === 'localhost' || u.hostname === '127.0.0.1' || u.hostname === '[::1]';
    } catch (e) { return false; }
  }

  var RETRY_MS = 1000;

  /** Connects and calls handlers as lines arrive. Returns { close() }.
   *  Keeps trying: if the connection cannot be made, closes with no data, or the stream ends, it tries again about once a
   *  second until close() is called. h.waiting(true) is called while no samples are arriving on the current connection and
   *  h.waiting(false) when lines arrive again, so the page can show a quiet status. The page can be opened before the run starts. */
  function connect(url, h) {
    if (!isLocal(url)) { h.error(new Error('live URL must be localhost')); return { close: function () {} }; }
    var closed = false, ctl = null, timer = null;
    var waiting = h.waiting || function () {};
    function attempt() {
      timer = null;
      if (closed) return;
      var dec = new TextDecoder(), buf = '', got = false;
      ctl = new AbortController();
      var mine = ctl;
      function again() { if (!closed && !timer) { waiting(true); timer = setTimeout(attempt, RETRY_MS); } }
      function line(s) {
        s = s.trim();
        if (!s) return;
        var o;
        try { o = JSON.parse(s); } catch (e) { return; }
        if (!got) { got = true; waiting(false); }
        if (o.type === 'header') h.header(o);
        else if (o.type === 'commit') h.commit(o);
        else if (o.type === 'event') h.event(o);
        else if (o.type === 'check') h.check(o);
      }
      fetch(url, { signal: mine.signal }).then(function (resp) {
        if (!resp.ok || !resp.body) { again(); return; }
        var rd = resp.body.getReader();
        (function pump() {
          rd.read().then(function (r) {
            if (r.done) { if (buf) line(buf); buf = ''; if (got) h.end(); again(); return; }
            buf += dec.decode(r.value, { stream: true });
            var parts = buf.split('\n');
            buf = parts.pop();
            parts.forEach(line);
            pump();
          }).catch(function (e) { if (e.name !== 'AbortError') again(); });
        })();
      }).catch(function (e) { if (e.name !== 'AbortError') again(); });
    }
    waiting(true);
    attempt();
    return { close: function () { closed = true; if (timer) clearTimeout(timer); if (ctl) ctl.abort(); } };
  }

  /** Convert a live header line into a ring-style header object. */
  function headerFrom(o) {
    var s = o.scene || {};
    return {
      cps: 1e9, t0: 0n, period: (o.period_ms || 5) * 1e6, periodS: (o.period_ms || 5) / 1000, nRecords: 0, capacity: 0,
      dropped: 0, totalReleases: o.total_releases || 0, clampCount: 0, runId: o.run_id || 'live', label: o.label || 'live stream',
      goal: o.goal || [0, 0], staleMs: o.stale_ms || 100,
      build: o.build === 1 || /^bounded$/i.test(o.build || '') ? 1 : o.build === 2 || /^shared$/i.test(o.build || '') ? 2 : 0,
      scene: { L1: s.L1 || 0.4, L2: s.L2 || 0.3, w: s.w || 0.03, box: s.box || [-0.2, -0.4, 0, -0.2],
               jmin: s.jmin || [-1.5, -3.2], jmax: s.jmax || [3, 0.1], aMax: s.aMax || 6 }
    };
  }

  KC.live = { connect: connect, headerFrom: headerFrom, isLocal: isLocal };
})();
