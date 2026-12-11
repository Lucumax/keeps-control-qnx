// Screenshots for docs/shots/ (Playwright, headless Chromium with software WebGL).
//   node view/test/shots.mjs          film mode (V2): docs/shots/v2_<state>_<size>[_light].png (V2; V1 shots stay as v1_*)
//   node view/test/shots.mjs --q2     the older replay-mode shots (docs/shots/q2_*.png)
// Film shots: moving, reject, braking, holding, resumed at 390, 1440 and 1920x1080, plus light theme at 1440.
// Every film shot is of the VIEW FIXTURE "kill" run and says "HOST SIMULATION replay" on screen (a host replay, not QNX).
// Waits on window.__viewState (headline), never on timers.
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath, pathToFileURL } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const viewDir = path.resolve(here, '..');
const outDir = path.resolve(viewDir, '..', 'docs', 'shots');
const require = createRequire(path.join(viewDir, 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(outDir, { recursive: true });
const page_url = pathToFileURL(path.join(viewDir, 'index.html')).href;
const args = ['--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'];
const browser = await chromium.launch({ args });

if (process.argv.includes('--q2')) {
  const kill = JSON.parse(fs.readFileSync(path.join(viewDir, 'hostsim', 'hostsim.js'), 'utf8').replace(/^[\s\S]*?window\.KC_HOSTSIM = /, '').replace(/;\s*$/, '')).kill.check.fault_analysis;
  const tf = kill.t_f_s;
  const SHOTS = [
    ['hostsim-kill', tf + 0.002, 'onset', ''], ['hostsim-kill', tf + kill.braking_begins_ms / 1000 + 0.012, 'braking', ''],
    ['hostsim-kill', tf + kill.settled_ms / 1000 + 0.03, 'settled', ''], ['hostsim-kill', tf + kill.restart_ms / 1000 + 0.25, 'recovery', ''],
    ['fixture-control', 1.15, 'reject_fixture', '']
  ];
  for (const [w, vp, mobile] of [['1440', { width: 1440, height: 900 }, false], ['390', { width: 390, height: 844 }, true]]) {
    for (const [run, t, name, extra] of SHOTS) {
      const page = await browser.newPage({ viewport: vp, deviceScaleFactor: mobile ? 2 : 1, isMobile: mobile, hasTouch: mobile });
      await page.goto(page_url + '?run=' + run + '&t=' + t.toFixed(3) + '&paused=1' + extra);
      await page.waitForSelector('[data-hook-ready]');
      await page.waitForFunction(() => window.__viewState && window.__viewState.frames > 5);
      const file = path.join(outDir, 'q2_' + name + '_' + w + '.png');
      await page.screenshot({ path: file, fullPage: mobile }); console.log(file); await page.close();
    }
  }
} else {
  const fx = JSON.parse(fs.readFileSync(path.join(viewDir, 'fixtures', 'fixtures.js'), 'utf8').replace(/^[\s\S]*?window\.KC_FIXTURES = /, '').replace(/;\s*$/, ''));
  const fa = fx.kill.check.fault_analysis, tf = fa.t_f_s, rejT = fx.kill.check.plan.reject.t;
  const STATES = [['moving', 0.6, 'Moving'], ['reject', rejT + 0.5, 'Moving'], ['braking', tf + fa.braking_begins_ms / 1000 + 0.03, 'Braking'],
    ['holding', tf + fa.restart_ms / 1000 - 0.1, 'Holding'], ['resumed', tf + fa.restart_ms / 1000 + 0.15, 'Motion resumed']];
  const SIZES = [['390', { width: 390, height: 844 }, true, ''], ['1440', { width: 1440, height: 900 }, false, ''], ['1920', { width: 1920, height: 1080 }, false, ''],
    ['1440', { width: 1440, height: 900 }, false, '&theme=light']];
  for (const [w, vp, mobile, theme] of SIZES) {
    for (const [name, t, headline] of STATES) {
      const page = await browser.newPage({ viewport: vp, deviceScaleFactor: mobile ? 2 : 1, isMobile: mobile, hasTouch: mobile });
      await page.goto(page_url + '?run=fixture-kill&film=1&t=' + t.toFixed(3) + '&paused=1' + theme);
      await page.waitForSelector('[data-hook-ready]');
      await page.waitForFunction((h) => window.__viewState && window.__viewState.headline === h && window.__viewState.frames > 5, headline, { timeout: 30000 });
      const file = path.join(outDir, 'v2_' + name + '_' + w + (theme ? '_light' : '') + '.png');
      await page.screenshot({ path: file, fullPage: mobile });
      console.log(file);
      await page.close();
    }
  }
}
await browser.close();
