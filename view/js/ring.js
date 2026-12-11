/* Ring dump reader (docs/RING_FORMAT.md, versions 1 and 2) and planar arm helpers.
 * Written for the operator page; it shares no code with the checker or validator.
 * Classic script (no modules) so the page opens from file://. */
(function () {
  'use strict';
  var KC = (window.KC = window.KC || {});

  var HDR = 320, REC = 32;
  var EVENT_NAMES = { 1: 'FAULT_REQ', 2: 'FAULT_OBS', 3: 'DETECT', 4: 'FENCE', 5: 'ALERT', 6: 'RESPAWN', 7: 'KILL' };
  var BUILD_NAMES = { 0: 'unspecified', 1: 'bounded', 2: 'shared' };
  var FAULT_NAMES = { 0: 'none', 1: 'kill', 2: 'hang', 3: 'flood', 4: 'freeze' };

  function b64ToBytes(b64) {
    var bin = atob(b64);
    var out = new Uint8Array(bin.length);
    for (var i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
  }

  function cstr(bytes, off, len) {
    var s = '';
    for (var i = 0; i < len; i++) {
      var c = bytes[off + i];
      if (c === 0) break;
      s += String.fromCharCode(c);
    }
    return s;
  }

  /** Parse a ring dump. Returns { header, commits, events, missed }.
   *  Time axis: t = (stamp - t0) / cps seconds. Angles in radians, speeds in rad/s. */
  function parseRing(buf) {
    var u8 = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
    var dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
    if (u8.length < HDR || cstr(u8, 0, 8) !== 'KCRING01') throw new Error('not a KCRING01 ring dump');
    var version = dv.getUint32(8, true);
    if (version !== 1 && version !== 2) throw new Error('unsupported ring version ' + version);
    var recSize = dv.getUint32(12, true);
    if (recSize !== REC) throw new Error('unexpected record size ' + recSize);
    var cps = Number(dv.getBigUint64(16, true));
    var t0 = dv.getBigUint64(24, true);
    var period = Number(dv.getBigUint64(32, true));
    var nRec = dv.getUint32(40, true);
    var scene = [];
    for (var i = 0; i < 12; i++) scene.push(dv.getFloat64(208 + 8 * i, true));
    var header = {
      version: version, build: version >= 2 ? u8[304] : 0, fault: version >= 2 ? u8[305] : 0, flags: version >= 2 ? u8[306] : 0,
      cps: cps, t0: t0, period: period, periodS: period / cps,
      nRecords: nRec, capacity: dv.getUint32(44, true), dropped: dv.getUint32(48, true),
      totalReleases: dv.getUint32(52, true), clampCount: Number(dv.getBigUint64(56, true)),
      runId: cstr(u8, 64, 32), label: cstr(u8, 96, 96),
      goal: [dv.getInt32(192, true) * 1e-6, dv.getInt32(196, true) * 1e-6],
      staleMs: dv.getUint32(200, true),
      scene: { L1: scene[0], L2: scene[1], w: scene[2], box: [scene[3], scene[4], scene[5], scene[6]],
               jmin: [scene[7], scene[9]], jmax: [scene[8], scene[10]], aMax: scene[11] }
    };
    if (u8.length < HDR + nRec * REC) throw new Error('ring dump is truncated');
    var commits = [], events = [], missed = [];
    for (var r = 0; r < nRec; r++) {
      var o = HDR + r * REC;
      var id = dv.getUint32(o, true), kind = u8[o + 4];
      var stamp = dv.getBigUint64(o + 8, true);
      var t = Number(stamp - t0) / cps;
      if (kind === 0) {
        commits.push({
          idx: commits.length, id: id, gen: u8[o + 5], mode: u8[o + 6], src: u8[o + 7], t: t,
          out: [dv.getInt16(o + 16, true) * 1e-3, dv.getInt16(o + 18, true) * 1e-3],
          th: [dv.getInt32(o + 20, true) * 1e-6, dv.getInt32(o + 24, true) * 1e-6],
          om: [dv.getInt16(o + 28, true) * 1e-4, dv.getInt16(o + 30, true) * 1e-4]
        });
      } else if (kind === 1) {
        events.push({ code: id, name: EVENT_NAMES[id] || String(id), t: t,
                      a: dv.getUint32(o + 16, true), b: dv.getUint32(o + 20, true) });
      } else if (kind === 2) {
        missed.push({ id: id, t: t });
      }
      /* kind 3 (SRC, version 2) and any unknown kind: skipped. The checker uses SRC; the view does not. */
    }
    commits.sort(function (a, b) { return a.t - b.t; });
    commits.forEach(function (c, i) { c.idx = i; });
    events.sort(function (a, b) { return a.t - b.t; });
    return { header: header, commits: commits, events: events, missed: missed };
  }

  /** Forward kinematics: planar, base at origin, x right, y up, theta2 relative to link 1. */
  function fk(t1, t2, L1, L2) {
    var ex = L1 * Math.cos(t1), ey = L1 * Math.sin(t1);
    return { ex: ex, ey: ey, tx: ex + L2 * Math.cos(t1 + t2), ty: ey + L2 * Math.sin(t1 + t2) };
  }

  KC.ring = { parseRing: parseRing, b64ToBytes: b64ToBytes, fk: fk, EVENT_NAMES: EVENT_NAMES, FAULT_NAMES: FAULT_NAMES, BUILD_NAMES: BUILD_NAMES };
})();
