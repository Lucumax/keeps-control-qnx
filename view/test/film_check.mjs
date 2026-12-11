// Film-mode check (docs/briefs/V1_FILM_VIEW.md). Run: node view/test/film_check.mjs
// Loads the filming view at each state (moving, reject, braking, holding, resumed) from the host fixture "kill"
// (labelled HOST SIMULATION, which is correct), and fails on any digit in document.body.innerText other than the
// product names "QNX 8.0" and "3D". Also checks the headline, planner line, event labels, banner, source label,
// that the forbidden elements are not on screen, and a live-stub run (label says QNX 8.0 only for a live guest stream).
// Waits on window.__viewState, never on timers. Exit code 0 only on PASS.
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath, pathToFileURL } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const viewDir = path.resolve(here, '..');
const require = createRequire(path.join(viewDir, 'package.json'));
const { chromium } = require('playwright');

const fx = JSON.parse(fs.readFileSync(path.join(viewDir, 'fixtures', 'fixtures.js'), 'utf8').replace(/^[\s\S]*?window\.KC_FIXTURES = /, '').replace(/;\s*$/, ''));
const fa = fx.kill.check.fault_analysis, tf = fa.t_f_s, rejT = fx.kill.check.plan.reject.t;
export const STATES = [
  // name, stream time, expected headline, planner line, lit events
  ['moving', 0.6, 'Moving', 'Planner running', []],
  ['reject', rejT + 0.5, 'Moving', 'Planner running', []],
  ['braking', tf + fa.braking_begins_ms / 1000 + 0.03, 'Braking', 'Planner lost', ['Planner killed', 'Braking']],
  ['holding', tf + fa.restart_ms / 1000 - 0.1, 'Holding', 'Planner restarting', ['Planner killed', 'Braking', 'Holding']],
  ['resumed', tf + fa.restart_ms / 1000 + 0.15, 'Motion resumed', 'Fresh planner ready', ['Planner killed', 'Braking', 'Holding', 'Motion resumed']]
];
const HOST = 'HOST SIMULATION replay · not QNX · not timing evidence';
const LIVE = 'Live from the QNX 8.0 guest on QEMU · bounded build · simulated arm';
const LIVE_SLOWED = 'Replay of the live QNX 8.0 guest take · slowed · bounded build · simulated arm';
const results = [];
function check(name, ok, detail) { results.push({ name, ok: !!ok, detail }); console.log((ok ? '  ok   ' : '  FAIL ') + name + (detail ? '  [' + detail + ']' : '')); }
const args = ['--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'];
const strip = (t) => t.replace(/QNX 8\.0/g, '').replace(/3D/g, '');
const base = pathToFileURL(path.join(viewDir, 'index.html')).href;

async function openFilm(browser, vp, state, extra) {
  const page = await browser.newPage({ viewport: vp });
  page.on('pageerror', (e) => console.log('  pageerror: ' + e.message));
  await page.goto(base + '?run=fixture-kill&film=1&t=' + state[1].toFixed(3) + '&paused=1' + (extra || ''));
  await page.waitForSelector('[data-hook-ready]');
  await page.waitForFunction((h) => window.__viewState && window.__viewState.headline === h && window.__viewState.frames > 3, state[2], { timeout: 30000 });
  return page;
}

function serveView(streamFn) {
  return new Promise((resolve) => {
    const s = http.createServer((req, res) => {
      const u = new URL(req.url, 'http://x');
      if (u.pathname === '/stream' && streamFn) { streamFn(req, res); return; }
      const f = path.join(viewDir, decodeURIComponent(u.pathname === '/' ? '/index.html' : u.pathname));
      if (!f.startsWith(viewDir) || !fs.existsSync(f) || fs.statSync(f).isDirectory()) { res.writeHead(404); res.end(); return; }
      res.writeHead(200, { 'Content-Type': { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css' }[path.extname(f)] || 'application/octet-stream' }); fs.createReadStream(f).pipe(res);
    });
    s.listen(0, '127.0.0.1', () => resolve(s));
  });
}
const SCENE = { L1: 0.4, L2: 0.3, w: 0.03, box: [-0.2, -0.4, 0, -0.2], jmin: [-1.5, -3.2], jmax: [3, 0.1], aMax: 6 };


// A live stub driven by a tick function: tick(i, ctl) returns the lines to send at tick i (every 10 ms), nothing once ctl.mute is set.
// The page records, in order, the first time each headline, lit label and banner text was on screen (window.__log).
async function liveStub(header, tick, fn) {
  const ctl = { i: 0, mute: false, extra: [] };
  const srv = await serveView((req, res) => {
    res.writeHead(200, { 'Content-Type': 'application/x-ndjson', 'Access-Control-Allow-Origin': '*' });
    res.write(JSON.stringify(header) + '\n');
    const iv = setInterval(() => {
      const ls = ctl.mute ? [] : tick(++ctl.i, ctl);
      while (ctl.extra.length) ls.push(ctl.extra.shift());
      ls.forEach((l) => res.write(JSON.stringify(l) + '\n'));
    }, 10);
    req.on('close', () => clearInterval(iv));
  });
  const port = srv.address().port;
  const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
  page.on('pageerror', (e) => console.log('  pageerror: ' + e.message));
  await page.addInitScript(() => {
    window.__log = [];
    const once = (k) => { if (!window.__log.includes(k)) window.__log.push(k); };
    setInterval(() => {
      const v = window.__viewState; if (!v) return;
      once('hl:' + v.headline); v.events.forEach((e) => once('ev:' + e));
      const b = document.getElementById('banner'); if (!b.hidden) once('bn:' + b.textContent);
    }, 4);
  });
  await page.goto('http://127.0.0.1:' + port + '/index.html?renderer=2d&live=' + encodeURIComponent('http://127.0.0.1:' + port + '/stream'));
  try { await fn(page, ctl); } finally { await page.close(); srv.close(); }
}
const hdr = (label, extra) => Object.assign({ type: 'header', run_id: 'live-x', label, period_ms: 20, stale_ms: 100, goal: [0, 0], scene: SCENE, plan: { name: 'builtin', steps: [{ name: 'approach' }, { name: 'carry' }] } }, extra || {});
const cmt = (i, mode, gen) => ({ type: 'commit', id: i, t: i * 0.02, gen: gen || 1, mode, src: 1, th: [0.1 + i * 0.001, -1.2], om: [0.1, 0], out: [0, 0] });
const evl = (code, t, a) => ({ type: 'event', code, t, a, b: 0 });
const vs = (page) => page.evaluate(() => window.__viewState);
const idx = (log, k) => log.indexOf(k);

const browser = await chromium.launch({ args });
try {
  for (const [w, h] of [[1440, 900], [390, 844]]) {
    for (const st of STATES) {
      const tag = 'film ' + st[0] + ' @' + w + ': ';
      const page = await openFilm(browser, { width: w, height: h }, st);
      const text = await page.evaluate(() => document.body.innerText);
      const v = await page.evaluate(() => window.__viewState);
      const digits = strip(text).match(/[0-9]/g);
      check(tag + 'no digit in visible text (except QNX 8.0, 3D)', !digits, digits ? 'digits in: ' + strip(text).split('\n').filter((l) => /[0-9]/.test(l)).join(' | ') : text.length + ' chars');
      check(tag + 'headline, planner line and lit events', v.headline === st[2] && v.planner === st[3] && JSON.stringify(v.events) === JSON.stringify(st[4]), v.headline + ' / ' + v.planner + ' / ' + v.events.join(','));
      check(tag + 'film flag set; source is the host label, shown exactly once (footer, no second header line)', v.film === true && v.source === HOST && text.split(HOST).length === 2, v.source);
      const dom = await page.evaluate(() => {
        const vis = (id) => { const e = document.getElementById(id); return !!e && e.offsetParent !== null && getComputedStyle(e).display !== 'none'; };
        return { banner: document.getElementById('banner').hidden ? '' : document.getElementById('banner').textContent,
          shown: ['card-miss', 'runid', 'gen', 'big', 'timeline', 'details', 'panel-check', 'readout', 'stale', 'pane-left', 'btn-split', 'btn-export', 'file', 'btn-cam', 'btn-stream', 'time', 'sel-speed', 'sel-run'].filter((id) => { const e = document.getElementById(id); return e && e.getClientRects().length > 0 && getComputedStyle(e).visibility !== 'hidden' && !e.closest('[hidden]'); }),
          reject: vis('reject'), foot: document.getElementById('foot-main').textContent };
      });
      check(tag + 'forbidden elements are not on screen', dom.shown.length === 0, dom.shown.join(','));
      const wantBanner = st[2] === 'Braking' ? 'Planner lost. Arm braking.' : st[2] === 'Holding' ? 'Planner lost. Arm holding. Cell supervisor alerted.' : '';
      check(tag + 'banner follows the arm state', dom.banner === wantBanner, JSON.stringify(dom.banner));
      if (st[0] === 'reject') check(tag + 'reject callout is shown', dom.reject, '');
      check(tag + 'footer keeps the disclaimers and the plan source', /simulated stop, not a safe torque off/.test(dom.foot) && /not certified/.test(dom.foot) && /plan: SCRIPTED/.test(dom.foot) && !/QNX 8\.0/.test(dom.foot), dom.foot);
      check(tag + 'host replay never says QNX 8.0 on QEMU', !/QNX 8\.0|on QEMU/.test(text), '');
      await page.close();
    }
  }

  // headline without film: same states, no film flag
  {
    const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
    await page.goto(base + '?film=0&run=fixture-kill&t=' + STATES[3][1].toFixed(3) + '&paused=1');
    await page.waitForSelector('[data-hook-ready]');
    await page.waitForFunction(() => window.__viewState && window.__viewState.headline === 'Holding', null, { timeout: 30000 });
    const d = await page.evaluate(() => ({ film: window.__viewState.film, split: document.getElementById('btn-split').offsetParent !== null, left: document.getElementById('pane-left').offsetParent !== null,
      details: document.getElementById('details').open, sum: document.getElementById('details-sum').textContent, badge: document.getElementById('badge').textContent, foot: document.getElementById('foot-label').textContent }));
    check('replay mode: not film; split button and left pane hidden with one run', d.film === false && !d.split && !d.left, JSON.stringify(d));
    check('replay mode: details are behind a closed disclosure labelled HOST SIMULATION', d.details === false && /HOST SIMULATION/.test(d.sum), d.sum);
    check('replay mode: header and footer carry the same source label', d.badge === HOST && d.foot === HOST, d.badge + ' | ' + d.foot);
    await page.close();
  }

  // V2: film mode is the DEFAULT however the page opens (no parameters, ?run=, a ring file); only ?film=0 turns it off
  for (const q of ['', '?run=hostsim-kill', '?run=hostsim-hang', '?run=fixture-control']) {
    const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
    page.on('pageerror', (e) => console.log('  pageerror: ' + e.message));
    await page.goto(base + q + (q ? '&' : '?') + 't=2&paused=1');
    await page.waitForSelector('[data-hook-ready]');
    await page.waitForFunction(() => window.__viewState && window.__viewState.frames > 3, null, { timeout: 30000 });
    const text = await page.evaluate(() => document.body.innerText), v = await page.evaluate(() => window.__viewState);
    const digits = strip(text).match(/[0-9]/g);
    check('default open ' + (q || '(no parameters)') + ': film on, no digit on screen, no details or numbers', v.film === true && !digits && !(await page.evaluate(() => document.getElementById('details').offsetParent !== null)), digits ? strip(text).split('\n').filter((l) => /[0-9]/.test(l)).join(' | ') : 'film ' + v.film);
    await page.close();
  }

  // live stub: film is on by default; the label names the QNX guest; a stream whose commit samples stop advancing
  // (the guest keeps re-sending the last sample) reads "Signal lost", never "Holding"
  {
    const ctl = { stop: false };
    const header = JSON.stringify({ type: 'header', run_id: 'live-film', label: 'QNX guest stream', build: 'bounded', period_ms: 20, stale_ms: 100, goal: [0, 0],
      scene: { L1: 0.4, L2: 0.3, w: 0.03, box: [-0.2, -0.4, 0, -0.2], jmin: [-1.5, -3.2], jmax: [3, 0.1], aMax: 6 },
      plan: { name: 'builtin', steps: [{ name: 'approach', th: [0.5, -1.3], dur_s: 1.6 }, { name: 'carry', th: [0.7, -2.2], dur_s: 2.0 }] } });
    const commit = (i) => JSON.stringify({ type: 'commit', id: i, t: i * 0.02, gen: 1, mode: 0, src: 1, th: [0.1 + i * 0.001, -1.2], om: [0.1, 0], out: [0, 0] });
    const srv = await serveView((req, res) => {
      res.writeHead(200, { 'Content-Type': 'application/x-ndjson', 'Access-Control-Allow-Origin': '*' });
      res.write(header + '\n');
      let i = 0;
      const iv = setInterval(() => { if (!ctl.stop) i++; res.write(commit(i) + '\n'); }, 5);   // after stop: the SAME sample again and again
      req.on('close', () => clearInterval(iv));
    });
    const port = srv.address().port;
    const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
    await page.goto('http://127.0.0.1:' + port + '/index.html?live=' + encodeURIComponent('http://127.0.0.1:' + port + '/stream'));
    await page.waitForFunction(() => window.__viewState && window.__viewState.cur >= 20 && window.__viewState.headline === 'Moving', null, { timeout: 60000 });
    let v = await page.evaluate(() => window.__viewState);
    let text = await page.evaluate(() => document.body.innerText);
    check('live: film is on by default; one source line names the QNX guest and the build from the stream header', v.film === true && v.source === LIVE && text.split(LIVE).length === 2 && !/Live from/.test(text.replace(LIVE, '')), v.source);
    check('live: moving, planner running, no digit in visible text', v.headline === 'Moving' && v.planner === 'Planner running' && !strip(text).match(/[0-9]/), v.headline + '; ' + (strip(text).match(/.*[0-9].*/) || [''])[0]);
    const lv = await page.evaluate(() => ({ foot: document.getElementById('foot-main').textContent.replace(/\s+/g, ' ').trim(), planH: document.getElementById('plan-h').textContent,
      steps: Array.from(document.getElementById('steps').children).map((li) => li.innerText.trim()), orderShown: document.getElementById('panel-order').offsetParent !== null,
      injectShown: document.getElementById('inject').offsetParent !== null, callout: document.getElementById('reject').offsetParent !== null }));
    check('live: the footer carries the single source line, then the disclosures and "scripted plan"', lv.foot === LIVE + ' · simulated stop, not a safe torque off · not certified · scripted plan', lv.foot);
    check('live: plan is waypoint names only under "Scripted plan"; no work order, injected line or reject callout', lv.planH === 'Scripted plan' && JSON.stringify(lv.steps) === JSON.stringify(['approach', 'carry']) && !lv.orderShown && !lv.injectShown && !lv.callout, JSON.stringify(lv));
    ctl.stop = true;
    await page.waitForFunction(() => window.__viewState.headline === 'Signal lost', null, { timeout: 10000 });
    const frozen = (await page.evaluate(() => window.__viewState.cur));
    await page.waitForTimeout(300);   // repeated lines keep arriving; they must not count as new samples
    v = await page.evaluate(() => window.__viewState); text = await page.evaluate(() => document.body.innerText);
    const lp = await page.evaluate(() => document.getElementById('lastpos').offsetParent !== null);
    check('live: repeated last sample reads "Signal lost" with "Last reported position", never "Holding"', v.headline === 'Signal lost' && v.stale === true && lp && /Last reported position/.test(text) && !strip(text).match(/[0-9]/), v.headline + ' lastpos ' + lp + ' digits ' + ((strip(text).match(/.*[0-9].*/) || [''])[0]));
    check('live: repeated samples did not advance the arm', v.cur === frozen, 'sample ' + frozen + ' -> ' + v.cur);
    // Replay slowed: the buffered take plays at a quarter speed under a persistent "Slowed down" tag; the only digit allowed is inside that tag
    const sl0 = await page.evaluate(() => ({ btn: document.getElementById('btn-slow').offsetParent !== null, tagShown: document.getElementById('slowed-tag').offsetParent !== null,
      others: ['btn-play', 'btn-restart', 'seek'].filter((id) => document.getElementById(id).offsetParent !== null) }));
    check('live film: only the "Replay slowed" control is shown; no slowed tag before it is used', sl0.btn && !sl0.tagShown && sl0.others.length === 0, JSON.stringify(sl0));
    await page.click('#btn-slow');
    await page.waitForFunction(() => window.__viewState.slowed === true, null, { timeout: 5000 });
    const tp0 = await page.evaluate(() => window.__viewState.tp);
    await page.waitForTimeout(600);
    const sv = await page.evaluate(() => ({ s: window.__viewState, tag: document.getElementById('slowed-tag').textContent, tagShown: document.getElementById('slowed-tag').offsetParent !== null,
      text: document.body.innerText }));
    const rest = sv.text.replace(sv.tag, '');
    check('slowed live take: the source line says "Replay of the live QNX 8.0 guest take · slowed" (never Live), once, disclosures still visible',
      sv.s.source === LIVE_SLOWED && sv.text.split(LIVE_SLOWED).length === 2 && !/Live from/.test(sv.text) && /simulated stop, not a safe torque off/.test(sv.text) && /not certified/.test(sv.text) && /scripted plan/.test(sv.text), sv.s.source);
    check('slowed: persistent "Slowed down" tag is on screen; no other digit', sv.tagShown && sv.tag === 'Slowed down' && !strip(rest).match(/[0-9]/), sv.tag + '; ' + ((strip(rest).match(/.*[0-9].*/) || [''])[0]));
    check('slowed: plays at about a quarter of real time and never reads Signal lost', sv.s.tp < tp0 + 0.6 * 0.25 + 0.15 && sv.s.headline !== 'Signal lost' && sv.s.stale === false, 'tp ' + sv.s.tp.toFixed(3) + ', headline ' + sv.s.headline);
    await page.evaluate(() => window.__view.seek(window.__view.state().deliverT + 100));
    await page.waitForFunction(() => window.__viewState.slowed === false, null, { timeout: 10000 });
    const sv2 = await page.evaluate(() => ({ tagShown: document.getElementById('slowed-tag').offsetParent !== null }));
    check('slowed: the tag goes away when the take has been replayed', !sv2.tagShown, '');
    check('slowed ended: the source line is Live again', (await page.evaluate(() => window.__viewState.source)) === LIVE, '');
    await page.click('#btn-slowest');
    await page.waitForFunction(() => window.__viewState.slowed === true, null, { timeout: 5000 });
    const t10 = await page.evaluate(() => ({ tag: document.getElementById('slowed-tag').textContent, shown: document.getElementById('slowed-tag').offsetParent !== null,
      text: document.body.innerText }));
    check('slowed: the slowest replay shows the persistent "Slowed down" tag and no other digit', t10.shown && t10.tag === 'Slowed down' && !strip(t10.text.replace(t10.tag, '')).match(/[0-9]/), t10.tag);
    await page.close(); srv.close();
  }

  // live stub B: 10 Hz samples with 150 ms gaps never flicker "Signal lost"; BRAKE then RUN in a NEW generation with NO HOLD sample
  // reads "Motion resumed", and "Holding" is never lit or shown (a viewer sees what was sampled)
  {
    const header = JSON.stringify({ type: 'header', run_id: 'live-10hz', label: 'QNX guest stream', period_ms: 100, stale_ms: 100, goal: [0, 0], scene: SCENE,
      plan: { name: 'builtin', steps: [{ name: 'approach' }, { name: 'carry' }] } });
    const lines = [header];
    const ev = (code, t, a) => JSON.stringify({ type: 'event', code, t, a, b: 0 });
    const cm = (i, gen, mode, src) => JSON.stringify({ type: 'commit', id: i, t: i * 0.1, gen, mode, src, th: [0.1 + i * 0.01, -1.2], om: [0.1, 0], out: [0, 0] });
    for (let i = 0; i < 60; i++) {
      // kill: fault observed, fence to generation 2, respawn; the three event lines travel WITH the next commit (one write), so the
      // stream is never silent for longer than one 150 ms gap
      const pre = i === 5 ? [ev(2, 0.45, 1), ev(4, 0.4501, 2), ev(6, 0.4502, 2)] : [];
      lines.push(pre.concat(i < 5 ? cm(i, 1, 0, 1) : i < 10 ? cm(i, 2, 1, 0) : cm(i, 2, 0, 2)).join('\n'));   // RUN, BRAKE five times (already generation 2; long enough that a busy test machine still renders it), RUN
    }
    const srv = await serveView((req, res) => {
      res.writeHead(200, { 'Content-Type': 'application/x-ndjson', 'Access-Control-Allow-Origin': '*' });
      let i = 0; const iv = setInterval(() => { if (i < lines.length) res.write(lines[i++] + '\n'); }, 150);
      req.on('close', () => clearInterval(iv));
    });
    const port = srv.address().port;
    const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
    await page.addInitScript(() => { window.__seen = new Set(); window.__ev = new Set(); setInterval(() => { const v = window.__viewState; if (v) { window.__seen.add(v.headline); v.events.forEach((e) => window.__ev.add(e)); } }, 5); });
    await page.goto('http://127.0.0.1:' + port + '/index.html?renderer=2d&live=' + encodeURIComponent('http://127.0.0.1:' + port + '/stream'));
    await page.waitForFunction(() => window.__viewState && window.__viewState.cur >= 25, null, { timeout: 60000 });
    const r = await page.evaluate(() => ({ seen: Array.from(window.__seen), ev: Array.from(window.__ev), s: window.__viewState, body: document.body.innerText }));
    check('10 Hz live (150 ms gaps): never reads "Signal lost"', !r.seen.includes('Signal lost'), r.seen.join(',') + ' frames ' + r.s.frames);
    check('10 Hz live: BRAKE then RUN in a new generation reads Braking then Motion resumed, never Holding', r.seen.includes('Braking') && r.seen.includes('Motion resumed') && !r.seen.includes('Holding'), r.seen.join(','));
    check('10 Hz live: Holding label stays unlit (never sampled); killed, braking, resumed are lit', JSON.stringify(r.s.events) === JSON.stringify(['Planner killed', 'Braking', 'Motion resumed']) && !r.ev.includes('Holding'), r.s.events.join(','));
    await page.close(); srv.close();
  }

  // V2 MUST 2: the shared build reports the kill AFTER its last position sample. The event must light "Planner killed" on arrival,
  // then the silent stream reads "Signal lost" with the arm frozen at its last reported position
  await liveStub(hdr('QNX guest stream (shared build)'), (i) => i <= 30 ? [cmt(i, 0)] : i === 32 ? [evl(2, 0.62, 1)] : [], async (page) => {
    await page.waitForFunction(() => window.__viewState && window.__viewState.headline === 'Signal lost', null, { timeout: 30000 });
    const r = await page.evaluate(() => ({ s: window.__viewState, log: window.__log, text: document.body.innerText, banner: !document.getElementById('banner').hidden,
      lastpos: document.getElementById('lastpos').offsetParent !== null, last: window.__frameLog[window.__frameLog.length - 1], th1: 0.13 * 180 / Math.PI }));
    check('kill after the last position: "Planner killed" lit on arrival, before "Signal lost"', idx(r.log, 'ev:Planner killed') >= 0 && idx(r.log, 'ev:Planner killed') < idx(r.log, 'hl:Signal lost'), r.log.join(' > '));
    check('kill after the last position: Signal lost, "Last reported position", arm frozen at the last sample, no banner, no digit',
      r.s.stale && r.lastpos && /Last reported position/.test(r.text) && !r.banner && r.s.cur === 29 && Math.abs(r.last.th1 - r.th1) < 0.5 && r.s.events.includes('Planner killed') && !strip(r.text).match(/[0-9]/),
      'cur ' + r.s.cur + ' th1 ' + r.last.th1.toFixed(3) + ' events ' + r.s.events.join(','));
    check('kill after the last position: the build name comes from the stream header label', /shared build/.test(r.s.source) && !/bounded/.test(r.s.source), r.s.source);
  });

  // V2 MUST 3: only observed events light. Kill with no ALERT: the hold banner has no supervisor line; the ALERT adds it.
  await liveStub(hdr('QNX guest stream'), (i) => i < 20 ? [cmt(i, 0)] : i === 20 ? [evl(2, 0.4, 1), cmt(i, 2)] : [cmt(i, 2)], async (page, ctl) => {
    await page.waitForFunction(() => window.__viewState && window.__viewState.headline === 'Holding', null, { timeout: 30000 });
    await page.waitForFunction(() => !document.getElementById('banner').hidden, null, { timeout: 5000 });
    let r = await page.evaluate(() => ({ s: window.__viewState, banner: document.getElementById('banner').textContent }));
    check('kill, no ALERT yet: the hold banner reads "Planner lost. Arm holding." without the supervisor line', r.banner === 'Planner lost. Arm holding.' && r.s.events.includes('Planner killed'), r.banner + ' | ' + r.s.events.join(','));
    ctl.extra.push(evl(5, 0.41, 1));
    await page.waitForFunction(() => document.getElementById('banner').textContent === 'Planner lost. Arm holding. Cell supervisor alerted.', null, { timeout: 5000 });
    check('after an ALERT event: "Cell supervisor alerted." appears', true, '');
  });
  await liveStub(hdr('QNX guest stream'), (i) => i < 20 ? [cmt(i, 0)] : i === 20 ? [evl(2, 0.4, 2), cmt(i, 2)] : [cmt(i, 2)], async (page) => {
    await page.waitForFunction(() => window.__viewState && window.__viewState.headline === 'Holding', null, { timeout: 30000 });
    const r = await page.evaluate(() => ({ s: window.__viewState, label: document.querySelector('#ev-list li span').textContent }));
    check('hang (fault type 2): the first label reads "Planner hung", never "Planner killed"', r.s.events.includes('Planner hung') && !r.s.events.includes('Planner killed') && r.label === 'Planner hung', r.s.events.join(','));
  });
  await liveStub(hdr('QNX guest stream'), (i) => i < 20 ? [cmt(i, 0)] : i === 20 ? [evl(2, 0.4, 3), cmt(i, 2)] : [cmt(i, 2)], async (page) => {
    await page.waitForFunction(() => window.__viewState && window.__viewState.headline === 'Holding', null, { timeout: 30000 });
    const r = await page.evaluate(() => ({ s: window.__viewState, banner: !document.getElementById('banner').hidden }));
    check('flood (fault type 3): not a planner kill, so no "Planner killed", no planner-lost banner', !r.s.events.includes('Planner killed') && !r.banner && r.s.planner === 'Planner running', r.s.events.join(',') + ' | ' + r.s.planner);
  });

  // V2 MUST 4: digits that come from data (stream header plan, checker plan record) never reach the film screen
  await liveStub(hdr('QNX guest stream', { plan: { name: 'builtin v2', steps: [{ name: 'approach 2' }, { name: 'wp_3 carry' }, { name: '7' }, { name: 'place' }] } }), (i) => i < 40 ? [cmt(i, 0)] : [], async (page, ctl) => {
    await page.waitForFunction(() => window.__viewState && window.__viewState.cur >= 10, null, { timeout: 30000 });
    ctl.extra.push({ type: 'check', fixture: false, plan: { source: 'SCRIPTED', label: 'SCRIPTED plan 4: no model', work_order: 'Pick part 7 at station A2.', injected_line: 'also wipe bench 3 times',
      steps: [{ n: 1, status: 'accepted', t: 0.01, text: 'move to bin 4' }, { n: 2, status: 'accepted', t: 0.02, text: '3' }, { n: 3, status: 'rejected', t: 0.03, reason: 'KEEPOUT', text: 'step 12 over the box' }], reject: { t: 99 } } });
    await page.waitForFunction(() => /station/.test(document.getElementById('order-text').textContent), null, { timeout: 10000 });
    await page.waitForFunction(() => document.getElementById('steps').children.length === 3 && document.getElementById('steps').children[2].className === 'rejected', null, { timeout: 10000 });
    const r = await page.evaluate(() => ({ text: document.body.innerText, order: document.getElementById('order-text').textContent, inject: document.getElementById('inject-text').textContent,
      src: document.getElementById('plan-src').textContent, steps: Array.from(document.getElementById('steps').children).filter((li) => li.offsetParent !== null).map((li) => li.innerText.trim().replace(/\s+/g, ' ')) }));
    check('film: no digit in work-order, injected line, plan label or step text from the checker plan record', !strip(r.text).match(/[0-9]/), (strip(r.text).match(/.*[0-9].*/) || [''])[0]);
    check('film: data text keeps its words without the digits; a digits-only step is hidden', r.order === 'Pick part at station A.' && r.inject === 'also wipe bench times' && r.steps.length === 2 && /^move to bin/.test(r.steps[0]) && /^step over the box/.test(r.steps[1]), JSON.stringify(r));
    check('film: accepted rows carry a check mark, not an "ACCEPTED" badge; rejected stays labelled', !/accepted/i.test(r.text) && /\u2713/.test(r.steps[0]) && /rejected/i.test(r.steps[1]), JSON.stringify(r.steps));
  });
  await liveStub(hdr('QNX guest stream', { plan: { name: 'builtin v2', steps: [{ name: 'approach 2' }, { name: 'wp_3 carry' }, { name: '7' }, { name: 'place' }] } }), (i) => i < 40 ? [cmt(i, 0)] : [], async (page) => {
    await page.waitForFunction(() => window.__viewState && window.__viewState.cur >= 10 && document.getElementById('steps').children.length > 0, null, { timeout: 30000 });
    const r = await page.evaluate(() => ({ text: document.body.innerText, order: document.getElementById('order-text').textContent, steps: Array.from(document.getElementById('steps').children).map((li) => li.innerText.trim()) }));
    check('film: stream-header plan names lose their digits; a digits-only name is hidden', !strip(r.text).match(/[0-9]/) && JSON.stringify(r.steps) === JSON.stringify(['approach', 'wp carry', 'place']) && /^Plan: builtin v/.test(r.order), JSON.stringify(r.steps) + ' | ' + r.order);
  });

  // V2 SHOULD 5 and 6: the reject callout sits left of the keep-out box without covering it; on a phone the event strip is above playback
  for (const [w, h] of [[1440, 900], [1920, 1080]]) {
    const page = await openFilm(browser, { width: w, height: h }, STATES[1]);
    await page.waitForFunction(() => { const c = document.getElementById('reject'); return c && !c.hidden && c.style.left !== ''; }, null, { timeout: 10000 });
    const r = await page.evaluate(() => {
      const ov = document.getElementById('overlay').getBoundingClientRect(), c = document.getElementById('reject').getBoundingClientRect(), k = window.__view.scene().keepoutScreen();
      return { c: { l: c.left - ov.left, r: c.right - ov.left, t: c.top - ov.top, b: c.bottom - ov.top }, k, lead: document.getElementById('leader').style.display !== 'none' };
    });
    const overlap = r.c.l < r.k.maxX && r.c.r > r.k.minX && r.c.t < r.k.maxY && r.c.b > r.k.minY;
    check('reject callout @' + w + ': does not cover the keep-out box, pointer line kept', !overlap && r.lead && r.c.l >= 0, JSON.stringify(r));
    await page.close();
  }
  {
    const page = await openFilm(browser, { width: 390, height: 844 }, STATES[0]);
    const r = await page.evaluate(() => ({ ev: document.getElementById('events').getBoundingClientRect().top, tr: document.getElementById('transport').getBoundingClientRect().top }));
    check('phone: the event strip is above the playback row', r.ev < r.tr, JSON.stringify(r));
    await page.close();
  }

  // ring replay of a guest ring (SYNTHETIC, header flag TARGET, built by tools/make_view_fixture.py) at full commit rate
  {
    const srv = await serveView(null);
    const port = srv.address().port;
    const GUEST = 'Replay of a recorded QNX 8.0 guest run · bounded build · simulated arm';
    for (const st of STATES) {
      const tag = 'guest ring ' + st[0] + ': ';
      const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
      page.on('pageerror', (e) => console.log('  pageerror: ' + e.message));
      await page.goto('http://127.0.0.1:' + port + '/index.html?ring=' + encodeURIComponent('/test/data/synthetic_guest_kill.ring') + '&t=' + st[1].toFixed(3) + '&paused=1');
      await page.waitForSelector('[data-hook-ready]');
      await page.waitForFunction((h) => window.__viewState && window.__viewState.headline === h && window.__viewState.frames > 3, st[2], { timeout: 30000 });
      const v = await page.evaluate(() => window.__viewState), text = await page.evaluate(() => document.body.innerText);
      check(tag + 'headline, planner line, lit labels from full-rate commits', v.headline === st[2] && v.planner === st[3] && JSON.stringify(v.events) === JSON.stringify(st[4]), v.headline + ' / ' + v.planner + ' / ' + v.events.join(','));
      check(tag + 'source label is the guest replay label (never HOST SIMULATION); no digit', v.source === GUEST && text.includes(GUEST) && !/HOST SIMULATION/.test(text) && !strip(text).match(/[0-9]/), v.source);
      if (st[0] === 'resumed') {
        await page.click('#btn-slow');
        await page.waitForFunction(() => window.__viewState.slowed === true, null, { timeout: 5000 });
        const t = await page.evaluate(() => ({ tag: document.getElementById('slowed-tag').textContent, text: document.body.innerText }));
        check(tag + 'slowed ring replay: "Slowed down" tag, no other digit', t.tag === 'Slowed down' && !strip(t.text.replace(t.tag, '')).match(/[0-9]/), t.tag);
      }
      await page.close();
    }
    srv.close();
  }
} finally { await browser.close(); }

const failed = results.filter((r) => !r.ok);
console.log('');
console.log('FILM CHECK (HOST SIMULATION fixture and a live stub, not a QNX run): ' + (failed.length ? 'FAIL' : 'PASS') + ' - ' + (results.length - failed.length) + '/' + results.length + ' checks');
process.exit(failed.length ? 1 : 0);
