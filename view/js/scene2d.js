/* 2D canvas fallback: the same data, drawn as a side view of the planar arm.
 * Used when WebGL is unavailable (or ?renderer=2d). Same interface as Scene3D. */
(function () {
  'use strict';
  var KC = (window.KC = window.KC || {});

  function Scene2D(container) {
    this.container = container;
    this.canvas = document.createElement('canvas');
    this.canvas.className = 'gl';
    this.canvas.setAttribute('aria-label', '2D view of the simulated arm (fallback)');
    container.appendChild(this.canvas);
    this.ctx = this.canvas.getContext('2d');
    this.ready = true;
    this.mode = 'fixed';
    this.angles = [0, 0];
    this.trail = [];
    this.reject = false;
    this.anchors = {};
    this.st = { th1: 0, th2: 0, mode: 0, stale: false, blk: 0 };
    this.scene = { L1: 0.4, L2: 0.3, w: 0.03, box: [-0.2, -0.4, 0, -0.2] };
    this.pickTip = [0.55, -0.2]; this.placeTip = [0.3, -0.02];
    this.ghost = []; this.rejectAnchor = null;
    this.resize();
  }
  var P = Scene2D.prototype;

  P.setRun = function (run) {
    this.scene = run.header.scene;
    var plan = run.check && run.check.plan, sc = this.scene, ghost = [], hit = null, b = sc.box;
    if (plan && plan.reject && plan.reject.path_theta) {
      plan.reject.path_theta.forEach(function (q) {
        var f = KC.ring.fk(q[0], q[1], sc.L1, sc.L2);
        ghost.push([f.tx, f.ty]);
        if (!hit && f.tx > b[0] && f.tx < b[2] && f.ty > b[1] && f.ty < b[3]) hit = { x: f.tx, y: f.ty, z: 0 };
      });
    }
    this.ghost = ghost; this.rejectAnchor = hit;
    this.pickTip = (plan && plan.pick_tip) || [0.55, -0.2];
    this.placeTip = (plan && plan.place_tip) || [0.3, -0.02];
    this.anchors.pick = { x: this.pickTip[0], y: this.pickTip[1] - 0.05, z: 0 };
    this.anchors.place = { x: this.placeTip[0], y: this.placeTip[1] - 0.05, z: 0 };
    this.anchors.keepout = { x: b[0], y: b[3], z: 0 };
    this.resetTrail();
  };
  P.setFaultGhost = function (th) { this.ghostTh = th; };
  P.showReject = function (on) { this.reject = !!on; };
  P.resetTrail = function () { this.trail = []; };
  P.pushTrail = function (x, y, mode) {
    var l = this.trail[this.trail.length - 1];
    if (l && Math.hypot(x - l[0], y - l[1]) < 0.0004) return;
    this.trail.push([x, y, mode]);
  };
  P.setPose = function (st) { this.st.th1 = st.th1; this.st.th2 = st.th2; this.angles = [st.th1, st.th2]; };
  P.getDrawnAngles = function () { return [this.angles[0] * 180 / Math.PI, this.angles[1] * 180 / Math.PI]; };
  P.setLook = function (st, dt) { this.st.mode = st.mode; this.st.stale = st.stale; this.st.blk = st.blk; this.t = (this.t || 0) + dt; };
  P.setOrbit = function () {};
  P.resize = function () {
    var c = this.container, dpr = Math.min(window.devicePixelRatio || 1, 2);
    this.w = Math.max(1, c.clientWidth); this.h = Math.max(1, c.clientHeight);
    this.canvas.width = this.w * dpr; this.canvas.height = this.h * dpr;
    this.dpr = dpr;
    // view box: x from -0.5 to 1.0 m, y from -0.6 to 0.8 m
    var sx = this.w / 1.5, sy = this.h / 1.4;
    this.scale = Math.min(sx, sy) * 0.92;
    this.ox = this.w / 2 - 0.25 * this.scale; this.oy = this.h / 2 + 0.1 * this.scale;
  };
  P.px = function (x, y) { return [this.ox + x * this.scale, this.oy - y * this.scale]; };
  P.keepoutScreen = function () {
    var b = this.scene.box, p0 = this.px(b[0], b[3]), p1 = this.px(b[2], b[1]);
    return { minX: Math.min(p0[0], p1[0]), maxX: Math.max(p0[0], p1[0]), minY: Math.min(p0[1], p1[1]), maxY: Math.max(p0[1], p1[1]) };
  };
  P.project = function (v) { var p = this.px(v.x, v.y); return { x: p[0], y: p[1], visible: true }; };

  P.render = function () {
    var c = this.ctx, s = this, sc = this.scene, st = this.st;
    c.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    c.fillStyle = '#080e16'; c.fillRect(0, 0, this.w, this.h);
    // table
    var tl = s.px(-0.5, -0.43), tr = s.px(1.0, -0.43);
    c.fillStyle = '#3a4554'; c.fillRect(tl[0], tl[1], tr[0] - tl[0], 10);
    // stands
    c.fillStyle = '#1c232d';
    [[this.pickTip, '#aab6c6'], [this.placeTip, '#2fe6ff']].forEach(function (e) {
      var top = s.px(e[0][0] - 0.04, e[0][1] - 0.0175), base = s.px(e[0][0] + 0.04, -0.43);
      c.fillStyle = '#1c232d'; c.fillRect(top[0], top[1], base[0] - top[0], base[1] - top[1]);
      c.fillStyle = e[1]; c.fillRect(top[0] - 4, top[1] - 3, base[0] - top[0] + 8, 3);
    });
    // keep-out box
    var b0 = s.px(sc.box[0], sc.box[3]), b1 = s.px(sc.box[2], sc.box[1]);
    c.fillStyle = 'rgba(255,42,60,0.22)'; c.fillRect(b0[0], b0[1], b1[0] - b0[0], b1[1] - b0[1]);
    c.strokeStyle = '#ff5a68'; c.lineWidth = 2; c.strokeRect(b0[0], b0[1], b1[0] - b0[0], b1[1] - b0[1]);
    // rejected ghost
    if (this.reject && this.ghost.length) {
      c.strokeStyle = '#ff334a'; c.lineWidth = 3; c.setLineDash([8, 6]); c.beginPath();
      this.ghost.forEach(function (p, i) { var q = s.px(p[0], p[1]); if (i) c.lineTo(q[0], q[1]); else c.moveTo(q[0], q[1]); });
      c.stroke(); c.setLineDash([]);
    }
    // applied path
    if (this.trail.length > 1) {
      c.lineWidth = 3; c.lineCap = 'round';
      for (var i = 1; i < this.trail.length; i++) {
        var a = s.px(this.trail[i - 1][0], this.trail[i - 1][1]), q = s.px(this.trail[i][0], this.trail[i][1]);
        c.strokeStyle = this.trail[i][2] ? '#ffc21a' : '#37f08a';
        c.beginPath(); c.moveTo(a[0], a[1]); c.lineTo(q[0], q[1]); c.stroke();
      }
    }
    if (this.ghostTh) {
      var gf = KC.ring.fk(this.ghostTh[0], this.ghostTh[1], sc.L1, sc.L2), g0 = s.px(0, 0), g1 = s.px(gf.ex, gf.ey), g2 = s.px(gf.tx, gf.ty);
      c.save(); c.setLineDash([7, 6]); c.lineCap = 'round'; c.lineWidth = 3; c.strokeStyle = 'rgba(47,230,255,0.8)';
      c.beginPath(); c.moveTo(g0[0], g0[1]); c.lineTo(g1[0], g1[1]); c.lineTo(g2[0], g2[1]); c.stroke(); c.restore();
    }
    // arm
    var f = KC.ring.fk(st.th1, st.th2, sc.L1, sc.L2), o = s.px(0, 0), e = s.px(f.ex, f.ey), t = s.px(f.tx, f.ty);
    var col = st.stale ? '#5b6672' : st.mode === 1 ? '#ffd24a' : '#e9eef4';
    c.lineCap = 'round'; c.lineWidth = sc.w * 2 * this.scale; c.strokeStyle = col;
    c.beginPath(); c.moveTo(o[0], o[1]); c.lineTo(e[0], e[1]); c.lineTo(t[0], t[1]); c.stroke();
    c.fillStyle = '#20262f';
    [o, e].forEach(function (p) { c.beginPath(); c.arc(p[0], p[1], 0.042 * s.scale, 0, 7); c.fill(); });
    c.fillStyle = st.stale ? '#5a6570' : '#2fe6ff';
    [o, e].forEach(function (p) { c.beginPath(); c.arc(p[0], p[1], 0.012 * s.scale, 0, 7); c.fill(); });
    // part
    var part = st.blk === 1 ? t : st.blk === 2 ? s.px(this.placeTip[0], this.placeTip[1]) : s.px(this.pickTip[0], this.pickTip[1]);
    c.fillStyle = '#b9c3cf'; c.fillRect(part[0] - 0.0175 * s.scale, part[1] - 0.0175 * s.scale, 0.035 * s.scale, 0.035 * s.scale);
    if (!st.stale && st.mode === 1) {
      var ph = ((this.t || 0) * 3) % 1;
      c.strokeStyle = 'rgba(255,194,26,' + (1 - ph) + ')'; c.lineWidth = 3;
      c.beginPath(); c.arc(t[0], t[1], 0.03 * s.scale * (1 + ph * 2.6), 0, 7); c.stroke();
    }
  };
  P.screenshotDataUrl = function () { return this.canvas.toDataURL('image/png'); };

  KC.Scene2D = Scene2D;
})();
