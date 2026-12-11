/* A run = parsed ring + checker JSON (or fixture JSON) + values derived from the samples.
 * Derived here: tip positions, the part state (on the pick stand, in the gripper, on the pad)
 * and the first applied recovery. Everything is computed from delivered samples and events;
 * nothing is advanced past the last sample. */
(function () {
  'use strict';
  var KC = (window.KC = window.KC || {});

  var DEFAULT_PICK = [0.55, -0.20], DEFAULT_PLACE = [0.30, -0.02];

  function Run(parsed, check) {
    this.header = parsed.header;
    this.commits = parsed.commits;
    this.events = parsed.events;
    this.missed = parsed.missed;
    this.check = check || null;
    this.isFixture = !!(check && check.fixture) || /^VIEW FIXTURE/.test(this.header.label);
    this.isHostSim = /^HOST SIMULATION/.test(this.header.label);
    this.live = false;
    this.blkIdx = 0;
    this.blkState = 0;
    this.recoveryIdx = -1;
    var plan = check && check.plan;
    this.pick = (plan && plan.pick_tip) || DEFAULT_PICK;
    this.place = (plan && plan.place_tip) || DEFAULT_PLACE;
    for (var i = 0; i < this.commits.length; i++) this.derive(i);
    this.findRecovery();
  }
  var P = Run.prototype;

  /** Tip position and part state for commit i (needs commits 0..i only). */
  P.derive = function (i) {
    var c = this.commits[i], sc = this.header.scene;
    var f = KC.ring.fk(c.th[0], c.th[1], sc.L1, sc.L2);
    c.tip = [f.tx, f.ty];
    var slow = Math.abs(c.om[0]) < 0.06 && Math.abs(c.om[1]) < 0.06;
    var st = i === 0 ? 0 : this.commits[i - 1].blk;
    if (st === 0 && slow && Math.hypot(f.tx - this.pick[0], f.ty - this.pick[1]) < 0.015) st = 1;
    else if (st === 1 && slow && Math.hypot(f.tx - this.place[0], f.ty - this.place[1]) < 0.015) st = 2;
    c.blk = st;
  };

  P.pushCommit = function (c) {
    c.idx = this.commits.length;
    this.commits.push(c);
    this.derive(c.idx);
    if (this.recoveryIdx < 0) this.findRecovery();
  };

  /** First applied recovery: first RUN commit sourced from the new generation after a FENCE. */
  P.findRecovery = function () {
    var fence = null, i;
    // Preferred: the checker JSON's restart_ms (the checker applies the full provenance rules).
    var fa = this.check && this.check.fault_analysis;
    if (fa && typeof fa.restart_ms === 'number' && typeof fa.t_f_s === 'number') {
      var tr = fa.t_f_s + fa.restart_ms / 1000 - 1e-7;
      for (i = 0; i < this.commits.length; i++) if (this.commits[i].t >= tr) { this.recoveryIdx = i; return; }
      return;
    }
    for (i = 0; i < this.events.length; i++) if (this.events[i].code === 4) { fence = this.events[i]; break; }
    if (fence) {
      for (i = 0; i < this.commits.length; i++) {
        var c = this.commits[i];
        if (c.t > fence.t && c.mode === 0 && c.src === fence.a && fence.a > 1) { this.recoveryIdx = i; return; }
      }
    }
    // Fallback when the stream carries no usable FENCE, and the rule for a live 10 Hz stream: the first RUN commit after
    // any BRAKE or HOLD commit that follows the fault, in a generation newer than the one in force at the fault. No HOLD
    // commit is required: the hold can be shorter than one telemetry interval, so a live stream may never sample it.
    var fault = null;
    for (i = 0; i < this.events.length; i++) if (this.events[i].code === 2) { fault = this.events[i]; break; }
    if (!fault) return;
    var g0 = 1, stopped = false;
    for (i = 0; i < this.commits.length; i++) {
      var d = this.commits[i];
      if (d.t <= fault.t) { g0 = d.gen; continue; }
      if (d.mode === 1 || d.mode === 2) stopped = true;
      else if (d.mode === 0 && stopped && d.gen > g0) { this.recoveryIdx = i; return; }
    }
  };

  /** Index of the first commit with the given mode at or after stream time t (cached once found); -1 when none yet. */
  P.firstModeAfter = function (mode, t) {
    var key = mode + '@' + t;
    this._fm = this._fm || {};
    if (this._fm[key] != null) return this._fm[key];
    var a = this.commits, i = Math.max(0, this.lastAtOrBefore(t));
    for (; i < a.length; i++) if (a[i].t >= t - 1e-9 && a[i].mode === mode) { this._fm[key] = i; return i; }
    return -1;
  };

  P.duration = function () {
    var n = this.commits.length;
    return n ? this.commits[n - 1].t : 0;
  };

  /** End of the take: the later of the last commit and the last event (the shared build can report the kill after its last position). */
  P.endT = function () {
    var d = this.duration(), e = this.events;
    for (var i = 0; i < e.length; i++) if (e[i].t > d) d = e[i].t;
    return d;
  };

  /** Index of the last commit with t <= x (binary search); -1 when none. */
  P.lastAtOrBefore = function (x) {
    var a = this.commits, lo = 0, hi = a.length - 1, r = -1;
    while (lo <= hi) {
      var m = (lo + hi) >> 1;
      if (a[m].t <= x) { r = m; lo = m + 1; } else hi = m - 1;
    }
    return r;
  };

  /** Fault numbers for the timeline strip, read from the checker JSON (never typed in). */
  P.timeline = function () {
    var ck = this.check, fa = ck && ck.fault_analysis;
    if (!fa || fa.braking_begins_ms == null) return null;
    var kind = ck.fault || (ck.expect) || 'kill';
    return {
      fault: kind,
      tFault: fa.t_f_s,
      points: [
        { key: 'fault', ms: 0, label: kind === 'hang' ? 'first missed heartbeat' : 'death observed', line: null },
        { key: 'brake', ms: fa.braking_begins_ms, label: 'braking', line: fa.brake_begin_line_ms || 105 },
        { key: 'settled', ms: fa.settled_ms, label: 'settled', line: 400 },
        { key: 'recovery', ms: fa.restart_ms, label: 'first applied recovery', line: 1000 }
      ]
    };
  };

  KC.Run = Run;
})();
