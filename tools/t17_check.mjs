// T17 check: 3D view fidelity (SPEC section 13, amendment v3.2).
//
//   node tools/t17_check.mjs [run-name ...]    default: hostsim-kill hostsim-hang hostsim-control fixture-kill
//   run names: hostsim-<cell> (results/hostsim, HOST SIMULATION, ring version 2) or fixture-<cell> (view/fixtures)
//
// Drives view/index.html headlessly (Playwright from view/node_modules), plays a recorded run,
// reads the page's frame log and checks, against an independent parse of the ring file:
//   1. every rendered frame's drawn joint angles are within 0.5 degrees of the ring sample it names,
//      and the named sample is the newest one at or before the stream clock (no extrapolation);
//   2. the page makes no network request outside localhost (file://, data: and blob: are local);
//   3. pausing the stream makes the stale greying fire (after 2 commit intervals) and clear on resume;
// plus smoke checks: file:// load, 2D fallback, live-stream stub.
// The ring is read from results/hostsim (or view/fixtures) directly, not from the page's embedded copy, so a stale
// embedded copy fails the check. The ring parser here is separate from the page's and from host/check.py (versions 1 and 2).
// No check waits on wall-clock timing: stale tests set the stream clock explicitly and wait for the page's own frame counter.
// Prints PASS or FAIL with counts. Exit code 0 only on PASS.
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath, pathToFileURL } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..');
const viewDir = path.join(root, 'view');
const require = createRequire(path.join(viewDir, 'package.json'));
const { chromium } = require('playwright');

const TOL_DEG = 0.5;
const names = process.argv.slice(2).length ? process.argv.slice(2) : ['hostsim-kill', 'hostsim-hang', 'hostsim-control', 'fixture-kill'];
function ringPath(name) {
  const [kind, cell] = name.split('-');
  return kind === 'hostsim' ? path.join(root, 'results', 'hostsim', cell + '.ring') : path.join(viewDir, 'fixtures', cell + '.ring');
}
function checkPath(name) { return ringPath(name).replace(/\.ring$/, '.check.json'); }
const results = [];
function check(name, ok, detail) { results.push({ name, ok: !!ok, detail }); console.log((ok ? '  ok   ' : '  FAIL ') + name + (detail ? '  [' + detail + ']' : '')); }

// ---- independent ring parser (Buffer based) --------------------------------------------
function readRing(file) {
  const b = fs.readFileSync(file);
  if (b.toString('ascii', 0, 8) !== 'KCRING01') throw new Error('bad magic ' + file);
  const cps = Number(b.readBigUInt64LE(16)), t0 = b.readBigUInt64LE(24), n = b.readUInt32LE(40);
  const commits = [];
  for (let i = 0; i < n; i++) {
    const o = 320 + 32 * i;
    if (b[o + 4] !== 0) continue;
    commits.push({ id: b.readUInt32LE(o), t: Number(b.readBigUInt64LE(o + 8) - t0) / cps,
      th1: b.readInt32LE(o + 20) * 1e-6 * 180 / Math.PI, th2: b.readInt32LE(o + 24) * 1e-6 * 180 / Math.PI });
  }
  commits.sort((a, c) => a.t - c.t);
  return { commits, periodS: Number(b.readBigUInt64LE(32)) / cps };
}

// ---- static server for view/ and a stub live stream ----------------------------------------
const MIME = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json', '.ring': 'application/octet-stream' };
function serve(liveLines, everyMs) {
  return new Promise((resolve) => {
    const srv = http.createServer((req, res) => {
      const u = new URL(req.url, 'http://x');
      if (u.pathname === '/stream' && liveLines) {
        res.writeHead(200, { 'Content-Type': 'application/x-ndjson', 'Access-Control-Allow-Origin': '*' });
        let i = 0;
        const iv = setInterval(() => {
          if (i >= liveLines.length) { clearInterval(iv); res.end(); return; }
          res.write(liveLines[i++] + '\n');
        }, everyMs || 5);
        req.on('close', () => clearInterval(iv));
        return;
      }
      const f = path.join(viewDir, decodeURIComponent(u.pathname === '/' ? '/index.html' : u.pathname));
      if (!f.startsWith(viewDir) || !fs.existsSync(f) || fs.statSync(f).isDirectory()) { res.writeHead(404); res.end(); return; }
      res.writeHead(200, { 'Content-Type': MIME[path.extname(f)] || 'application/octet-stream' });
      fs.createReadStream(f).pipe(res);
    });
    srv.listen(0, '127.0.0.1', () => resolve(srv));
  });
}

const launchArgs = ['--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'];

function isLocal(u) {
  if (u.startsWith('data:') || u.startsWith('blob:') || u.startsWith('about:')) return true;
  if (u.startsWith('file:')) return true;
  try { const x = new URL(u); return x.hostname === '127.0.0.1' || x.hostname === 'localhost'; } catch { return false; }
}

async function nextFrames(page, n) {
  const f = await page.evaluate(() => window.__viewState.frames);
  await page.waitForFunction((k) => window.__viewState.frames >= k, f + (n || 2), { timeout: 60000 });
}

async function openPage(browser, url, requests) {
  url += (url.includes('?') ? '&' : '?') + 'film=0';   // film mode is the default; this check reads the replay panels and numbers
  const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
  page.on('request', (r) => requests.push(r.url()));
  page.on('pageerror', (e) => console.log('  pageerror: ' + e.message));
  await page.goto(url);
  await page.waitForSelector('[data-hook-ready]', { timeout: 30000 });
  return page;
}

function compareFrames(frames, ring, label, quiet) {
  let worst = 0, bad = 0, ahead = 0, notNewest = 0, idMismatch = 0, usable = 0;
  const cs = ring.commits;
  for (const f of frames) {
    const c = cs[f.sample];
    if (!c) { bad++; continue; }
    usable++;
    const e = Math.max(Math.abs(f.th1 - c.th1), Math.abs(f.th2 - c.th2));
    worst = Math.max(worst, e);
    if (e > TOL_DEG) bad++;
    if (f.id !== c.id) idMismatch++;
    if (c.t > f.tp + 1e-9) ahead++;                       // drawn a sample from the future
    if (!f.streamPausedAtFrame && f.sample + 1 < cs.length && cs[f.sample + 1].t <= f.tp + 1e-9) notNewest++;
  }
  if (quiet) return bad;
  check(label + ': frame angles within ' + TOL_DEG + ' deg of ring samples', bad === 0 && usable > 0,
        usable + ' frames, worst ' + worst.toFixed(4) + ' deg, ' + bad + ' outside');
  check(label + ': every frame names the ring sample it drew (release id matches)', idMismatch === 0, idMismatch + ' mismatches');
  check(label + ': no frame draws a sample newer than the stream clock', ahead === 0, ahead + ' ahead');
  check(label + ': no frame lags the newest delivered sample (no extrapolation, no skipped delivery)', notNewest === 0, notNewest + ' lagging');
  return usable;
}

const server = await serve(null);
const port = server.address().port;
const base = 'http://127.0.0.1:' + port + '/index.html';
const browser = await chromium.launch({ args: launchArgs });
let totalFrames = 0;

try {
  for (const name of names) {
    console.log('run: ' + name);
    const ring = readRing(ringPath(name));
    const requests = [];
    const page = await openPage(browser, base + '?run=' + name + '&speed=' + (name === names[0] ? 2 : 4), requests);
    await page.waitForFunction(() => window.__viewState && window.__viewState.ended, null, { timeout: 120000 });
    const frames = await page.evaluate(() => window.__frameLog.slice());
    const st = await page.evaluate(() => window.__viewState);
    totalFrames += compareFrames(frames, ring, name);
    if (name === names[0]) {
      const skewed = frames.map((f) => ({ ...f, th1: f.th1 + 1.0 }));
      check('negative control: a 1 degree error in the drawn angle is detected', compareFrames(skewed, ring, name, true) === skewed.length, 'check flags ' + skewed.length + ' of ' + skewed.length + ' skewed frames');
    }
    check(name + ': page rendered with WebGL', st.renderer === '3d', 'renderer ' + st.renderer);
    const ext = requests.filter((u) => !isLocal(u));
    check(name + ': no network request outside localhost', ext.length === 0, requests.length + ' requests, ' + ext.length + ' external');
    await page.close();
  }

  // ---- labels and counters (what the page claims about each kind of data) ----------------------
  for (const name of names.filter((n, i) => i === 0 || n.startsWith('fixture'))) {
    console.log('labels: ' + name);
    const ck = JSON.parse(fs.readFileSync(checkPath(name), 'utf8'));
    const requests = [];
    const page = await openPage(browser, base + '?run=' + name + '&autoplay=0&t=1&paused=1', requests);
    await nextFrames(page, 2);
    const ui = await page.evaluate(() => ({
      badge: document.getElementById('badge').textContent, title: document.getElementById('tl-title').textContent,
      miss: document.getElementById('miss-val').textContent, term: document.getElementById('panel-check').hidden ? null : document.getElementById('check-term').textContent }));
    if (name.startsWith('hostsim')) {
      check(name + ': badge reads the host source label (V1: HOST SIMULATION replay, not QNX, not timing evidence)', ui.badge === 'HOST SIMULATION replay \u00b7 not QNX \u00b7 not timing evidence', ui.badge);
      check(name + ': timeline is titled from the checker result', /from the checker result/i.test(ui.title), ui.title);
      const expectMiss = ck.zero_missed_claim === true ? '0 missed' : ck.ids.k + ' missed';
      check(name + ': miss counter follows the checker JSON (0 missed only when k = 0)', ui.miss === expectMiss && (ck.zero_missed_claim === true) === (ck.ids.k === 0 && ck.ids.dropped === 0), 'page "' + ui.miss + '", JSON k ' + ck.ids.k);
      check(name + ': make check panel shows k of N, run ID and the HOST SIMULATION label', ui.term && ui.term.includes('missed releases ' + ck.ids.k + ' of ' + ck.releases) && ui.term.includes(ck.run_id) && ui.term.includes('HOST SIMULATION'), ui.term ? 'panel present' : 'no panel');
      const zeroLine = ui.term && ui.term.split('\n').some((l) => l.trim() === '0 missed');
      check(name + ': the line "0 missed" appears only when the JSON claims it', !!zeroLine === (ck.zero_missed_claim === true), 'line present ' + !!zeroLine);
    } else {
      check(name + ': badge reads the host source label (a fixture replay is a host replay, never QNX)', ui.badge === 'HOST SIMULATION replay \u00b7 not QNX \u00b7 not timing evidence', ui.badge);
      check(name + ': timeline is titled from the fixture\'s event times, never the checker result', /fixture's event times/i.test(ui.title) && !/checker/i.test(ui.title), ui.title);
      check(name + ': miss counter shows n/a (fixture)', ui.miss === 'n/a (fixture)', ui.miss);
      check(name + ': no make check panel for a fixture', ui.term === null, '');
    }
    await page.close();
  }

  // ---- split view (V1): hidden unless two real runs are loaded; no placeholder pane, never an invented left pane ------------
  {
    console.log('split view');
    const requests = [];
    const page = await openPage(browser, base + '?run=' + names[0] + '&view=split&autoplay=0&t=1&paused=1', requests);
    await nextFrames(page, 2);
    const sp = await page.evaluate(() => {
      const l = document.getElementById('pane-left'), b = document.getElementById('btn-split');
      return { paneShown: l.offsetParent !== null, btnShown: b.offsetParent !== null, canvases: l.querySelectorAll('canvas').length, mainCanvases: document.querySelectorAll('#pane-main canvas').length,
        split: document.getElementById('app').classList.contains('split') };
    });
    check('split: with one run the button and the left pane are hidden (?view=split is ignored)', !sp.paneShown && !sp.btnShown && !sp.split, JSON.stringify(sp));
    check('split: left pane draws nothing (no canvas, no stand-in arm)', sp.canvases === 0, sp.canvases + ' canvases');
    check('split: the one run is drawn', sp.mainCanvases === 1, sp.mainCanvases + ' canvas');
    await page.close();
  }

  // ---- stale greying on a paused stream: deterministic, the stream clock is set explicitly -----
  {
    console.log('stale greying');
    const name = names[0];
    const ring = readRing(ringPath(name));
    const requests = [];
    const page = await openPage(browser, base + '?run=' + name + '&speed=1&autoplay=0&t=2.0&paused=1', requests);
    await nextFrames(page, 2);
    const normal = await page.evaluate(() => ({ s: window.__viewState, paint: window.__view.scene().matPaint.color.getHex() }));
    check('stale: not stale while samples keep arriving', normal.s.stale === false, 'age ' + normal.s.ageMs.toFixed(2) + ' ms');
    const lastT = ring.commits[normal.s.cur].t;
    const threshold = 2 * ring.periodS * 1000;
    await page.evaluate(() => window.__view.pauseStream(true));
    await page.evaluate((t) => window.__view.setClock(t), lastT + (threshold - 1) / 1000);
    await nextFrames(page, 2);
    const under = await page.evaluate(() => window.__viewState);
    check('stale: 1 ms under 2 commit intervals of silence is not stale', under.stale === false && Math.abs(under.ageMs - (threshold - 1)) < 0.05, 'age ' + under.ageMs.toFixed(3) + ' ms, limit ' + threshold.toFixed(1) + ' ms');
    await page.evaluate((t) => window.__view.setClock(t), lastT + (threshold + 1) / 1000);
    await nextFrames(page, 4);
    const stale = await page.evaluate(() => ({
      s: window.__viewState, paint: window.__view.scene().matPaint.color.getHex(),
      chip: !document.getElementById('stale').hidden, chipText: document.getElementById('stale').textContent,
      card: document.getElementById('state-val').textContent, log: window.__frameLog.slice(-8) }));
    check('stale: flag fires once 2 commit intervals of silence have passed', stale.s.stale === true && Math.abs(stale.s.ageMs - (threshold + 1)) < 0.05, 'age ' + stale.s.ageMs.toFixed(3) + ' ms > ' + threshold.toFixed(1) + ' ms');
    check('stale: arm is greyed (paint colour changed) and the age chip shows', stale.paint !== normal.paint && stale.chip, 'paint ' + normal.paint.toString(16) + ' -> ' + stale.paint.toString(16) + ', chip "' + stale.chipText.trim() + '"');
    check('stale: headline says Signal lost (V1; never Holding)', stale.card === 'Signal lost', stale.card);
    const sl = stale.log.filter((f) => f.stale);
    const sameSample = sl.length >= 3 && sl.every((f) => f.sample === normal.s.cur);
    const c = ring.commits[normal.s.cur];
    const holds = sl.every((f) => Math.abs(f.th1 - c.th1) < TOL_DEG && Math.abs(f.th2 - c.th2) < TOL_DEG);
    check('stale: arm holds the last sample, nothing is extrapolated', sameSample && holds, sl.length + ' stale frames, all sample #' + normal.s.cur);
    await page.evaluate(() => window.__view.pauseStream(false));
    await nextFrames(page, 3);
    const back = await page.evaluate(() => ({ s: window.__viewState, paint: window.__view.scene().matPaint.color.getHex() }));
    check('stale: clears when the stream resumes', back.s.stale === false && back.paint === normal.paint, 'age ' + back.s.ageMs.toFixed(2) + ' ms');
    check('stale: no external request', requests.every(isLocal), requests.length + ' requests');
    await page.close();
  }

  // ---- file:// load ------------------------------------------------------------------------
  {
    console.log('file:// load');
    const requests = [];
    const page = await openPage(browser, pathToFileURL(path.join(viewDir, 'index.html')).href + '?run=hostsim-control&speed=4', requests);
    await page.waitForFunction(() => window.__viewState && window.__viewState.frames > 30, null, { timeout: 60000 });
    const st = await page.evaluate(() => window.__viewState);
    check('file://: page loads offline and draws frames', st.renderer === '3d' && st.frames > 30, 'renderer ' + st.renderer + ', ' + st.frames + ' frames');
    check('file://: no request outside the file system or localhost', requests.every(isLocal), requests.length + ' requests');
    await page.close();
  }

  // ---- 2D fallback --------------------------------------------------------------------------
  {
    console.log('2D fallback');
    const ring = readRing(ringPath('fixture-control'));
    const requests = [];
    const page = await openPage(browser, base + '?run=fixture-control&renderer=2d&speed=2', requests);
    await page.waitForFunction(() => window.__viewState && window.__viewState.ended, null, { timeout: 60000 });
    const frames = await page.evaluate(() => window.__frameLog.slice());
    const st = await page.evaluate(() => window.__viewState);
    check('2D fallback: renderer is the 2D canvas', st.renderer === '2d', st.renderer);
    totalFrames += compareFrames(frames, ring, '2D fallback');
    await page.close();
  }

  // ---- live stub ------------------------------------------------------------------------------
  {
    console.log('live stub');
    const ring = readRing(ringPath('fixture-control'));
    const lines = [JSON.stringify({ type: 'header', run_id: 'live-smoke', label: 'VIEW FIXTURE: live stub smoke test', period_ms: 5, stale_ms: 100,
      goal: [0, 0], scene: { L1: 0.4, L2: 0.3, w: 0.03, box: [-0.2, -0.4, 0, -0.2], jmin: [-1.5, -3.2], jmax: [3, 0.1], aMax: 6 } })];
    const first = ring.commits.slice(0, 160);
    for (const c of first) lines.push(JSON.stringify({ type: 'commit', id: c.id, t: c.t, gen: 1, mode: 0, src: 1, th: [c.th1 * Math.PI / 180, c.th2 * Math.PI / 180], om: [0, 0], out: [0, 0] }));
    const live = await serve(lines, 20);
    const lp = live.address().port;
    const requests = [];
    const page = await openPage(browser, 'http://127.0.0.1:' + lp + '/index.html?live=' + encodeURIComponent('http://127.0.0.1:' + lp + '/stream'), requests);
    await page.waitForFunction(() => window.__viewState && window.__viewState.cur >= 159, null, { timeout: 60000 });
    await page.waitForFunction(() => window.__viewState.stale === true, null, { timeout: 60000 });
    const frames = await page.evaluate(() => window.__frameLog.slice());
    const st = await page.evaluate(() => window.__viewState);
    let worst = 0;
    for (const f of frames) { const c = first[f.sample]; if (c) worst = Math.max(worst, Math.abs(f.th1 - c.th1), Math.abs(f.th2 - c.th2)); }
    const lastLine = first[first.length - 1], lastFrame = frames[frames.length - 1];
    check('live stub: frames drawn from streamed lines match them, and the last frame is the last line', frames.length >= 1 && worst <= TOL_DEG && lastFrame.sample === first.length - 1 && Math.abs(lastFrame.th1 - lastLine.th1) <= TOL_DEG, frames.length + ' frames, worst ' + worst.toFixed(4) + ' deg');
    check('live stub: goes stale when the stream ends', st.stale === true, 'age ' + (st.ageMs || 0).toFixed(0) + ' ms');
    check('live stub: no external request', requests.every(isLocal), requests.length + ' requests');
    await page.close();
    live.close();
  }

  // ---- live stub 2 (Q4 item C): the plan arrives in the header, and the generation chip shows the LATEST generation ------------------
  {
    console.log('live stub: plan in the header, latest generation');
    const plan = { name: 'builtin', steps: [{ name: 'approach', th: [0.5242, -1.3486], dur_s: 1.6 }, { name: 'descent', th: [0.1439, -1.1751], dur_s: 1.6 },
      { name: 'lift', th: [0.5242, -1.3486], dur_s: 1.2 }, { name: 'carry', th: [0.7743, -2.2983], dur_s: 2.0 }] };
    const lines = [JSON.stringify({ type: 'header', run_id: 'live-plan', label: 'VIEW FIXTURE: live plan and generation smoke test', period_ms: 5, stale_ms: 100,
      goal: [0, 0], scene: { L1: 0.4, L2: 0.3, w: 0.03, box: [-0.2, -0.4, 0, -0.2], jmin: [-1.5, -3.2], jmax: [3, 0.1], aMax: 6 }, plan })];
    const ev = (code, t, a) => JSON.stringify({ type: 'event', code, t, a, b: 0 });
    for (let i = 0; i < 90; i++) {
      const t = i * 0.005;
      if (i === 20) { lines.push(ev(2, t, 1)); lines.push(ev(4, t, 2)); }          // a kill: fault observed, fence to generation 2
      if (i === 50) { lines.push(ev(2, t, 2)); lines.push(ev(4, t, 3)); }          // a second fault: fence to generation 3
      lines.push(JSON.stringify({ type: 'commit', id: i, t, gen: i < 20 ? 1 : (i < 50 ? 2 : 3), mode: 0, src: 1, th: [0.1, -1.2], om: [0, 0], out: [0, 0] }));
    }
    const live = await serve(lines, 20);
    const lp = live.address().port;
    const page = await openPage(browser, 'http://127.0.0.1:' + lp + '/index.html?live=' + encodeURIComponent('http://127.0.0.1:' + lp + '/stream'), []);
    await page.waitForFunction(() => window.__viewState && window.__viewState.cur >= 89, null, { timeout: 60000 });
    const got = await page.evaluate(() => ({ gen: document.getElementById('gen-n').textContent, genHidden: document.getElementById('gen').hidden,
      steps: Array.from(document.getElementById('steps').children).map((li) => li.textContent), order: document.getElementById('order-text').textContent }));
    check('live stub 2: the generation chip shows the latest generation (3), not the first fence (2)', !got.genHidden && got.gen === '3', 'chip ' + got.gen);
    check('live stub 2: the plan from the header is shown: name and four steps', got.steps.length === 4 && /approach/.test(got.steps[0]) && /carry/.test(got.steps[3]) && /builtin/.test(got.order), got.steps.length + ' steps; ' + got.order);
    await page.close();
    live.close();
  }

  // ---- live retry: the page is opened BEFORE the stream exists and connects once it starts -----------------------------------------
  {
    console.log('live retry: page opened before the stream starts');
    const ring = readRing(ringPath('fixture-control'));
    const lines = [JSON.stringify({ type: 'header', run_id: 'live-retry', label: 'VIEW FIXTURE: live retry smoke test', period_ms: 5, stale_ms: 100,
      goal: [0, 0], scene: { L1: 0.4, L2: 0.3, w: 0.03, box: [-0.2, -0.4, 0, -0.2], jmin: [-1.5, -3.2], jmax: [3, 0.1], aMax: 6 } })];
    for (const c of ring.commits.slice(0, 40)) lines.push(JSON.stringify({ type: 'commit', id: c.id, t: c.t, gen: 1, mode: 0, src: 1, th: [c.th1 * Math.PI / 180, c.th2 * Math.PI / 180], om: [0, 0], out: [0, 0] }));
    const probe = await serve(null);
    const sp = probe.address().port;
    await new Promise((r) => probe.close(r)); // a port with nothing listening
    const pageSrv = await serve(null);
    const pp = pageSrv.address().port;
    // not openPage(): the ready flag is set only once a run exists, which is the point of this check
    const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
    page.on('pageerror', (e) => console.log('  pageerror: ' + e.message));
    await page.goto('http://127.0.0.1:' + pp + '/index.html?film=0&live=' + encodeURIComponent('http://127.0.0.1:' + sp + '/stream'));
    await page.waitForTimeout(2500);
    const before = await page.evaluate(() => ({ status: document.getElementById('live-status').hidden ? '' : document.getElementById('live-status').textContent, cur: window.__viewState ? window.__viewState.cur : -1 }));
    check('live retry: with nothing listening the page shows "Waiting for the QNX guest stream" and no sample', before.status === 'Waiting for the QNX guest stream' && before.cur < 0, JSON.stringify(before));
    const late = http.createServer((req, res) => {
      res.writeHead(200, { 'Content-Type': 'application/x-ndjson', 'Access-Control-Allow-Origin': '*' });
      let i = 0;
      const iv = setInterval(() => { if (i >= lines.length) { clearInterval(iv); res.end(); return; } res.write(lines[i++] + '\n'); }, 20);
      req.on('close', () => clearInterval(iv));
    });
    await new Promise((r) => late.listen(sp, '127.0.0.1', r));
    await page.waitForFunction(() => window.__viewState && window.__viewState.cur >= 30, null, { timeout: 30000 });
    const after = await page.evaluate(() => ({ hidden: document.getElementById('live-status').hidden }));
    check('live retry: the page connected after the stream started, and the status is gone while samples arrive', after.hidden === true, JSON.stringify(after));
    await page.close();
    late.close();
    pageSrv.close();
  }
} finally {
  await browser.close();
  server.close();
}

const failed = results.filter((r) => !r.ok);
console.log('');
console.log('T17 3D view fidelity on runs [' + names.join(', ') + '] (HOST SIMULATION and VIEW FIXTURE data, not a QNX run): ' +
  (failed.length ? 'FAIL' : 'PASS') + ' - ' + (results.length - failed.length) + '/' + results.length + ' checks, ' + totalFrames + ' frames compared with the ring');
process.exit(failed.length ? 1 : 0);
