#!/usr/bin/env python3
"""Independent checker for Keeps Control evidence rings (SPEC section 7).

It never imports, links or reads the validator (target/*.c, target/*.h).  The
scene numbers below are its OWN copy; the ring header carries the scene the
run declared and the checker reports any mismatch.  Standard library only.

From a ring dump (docs/RING_FORMAT.md) it recomputes: release IDs, lateness,
missed / missing / duplicate / dropped, braking start and limits, settling,
restart time, old-generation commands after fencing, and the keep-out test
with link segments, interpolation and the margin m.

Conventions the keep-out bound relies on (SPEC section 7): planar arm, fixed
base; theta1 is link 1's angle from the base x-axis; theta2 is the elbow angle
relative to link 1, so link 2's absolute angle is theta1 + theta2; angles are
unwrapped; the box is axis-aligned in the base frame; joint acceleration never
exceeds A_max.  Plant states are interpolated linearly between commits in
sub-steps of at most delta = 0.1 degrees per joint.  For consecutive commits
with MEASURED interval dt (from their stamps, not the nominal P) and the stated
timing uncertainty U (TIMING_UNC_S, proposed, the maintainer freezes):
  m = w + (L1+L2)*(delta/2 + A_max*(dt+U)^2/8) + L2*(delta/2 + A_max*(dt+U)^2/8)
and an interval is UNCHECKED (fails clearance) when the speed samples imply an
acceleration above A_max over dt+U.  U is zero (R2 item 2: computed from the measured
stamps exactly, no percentage tolerance); TIMING_UNC_S is the one documented place a
non-zero bound would go if a QNX run needs one, and it then enters both the margin and
the acceleration test.  An interval over 2P is UNCHECKED too.

Verdict by build (SPEC T10): for a SHARED build's hang and flood the late and missed
lines are FINDINGS, published as observed, not failures (hard errors still fail); the
bounded build's lines are unchanged.  `--scored` is a verdict only on the full matrix
(both builds, 60 s trials, matched seeds and plans); anything less prints UNSCORED.

It prints "0 missed" only when k = 0 (k = missed + missing + duplicate +
conflicting IDs, and nothing dropped), and only as its own verdict line: the
run ID and label from the ring header are sanitised (a field containing that
phrase, a newline or any non-printable byte is rejected).  Every number is a
HOST SIMULATION number when the ring header says so.

Ring format version 2 (docs/RING_FORMAT.md) adds the header identity (build,
observed fault, flood exposure) and SRC records (which command each RUN commit
is sourced from, with its generation and acceptance stamp).  A scored verdict
needs both: a ring without them cannot PASS.  Exit status: 0 pass, 1 fail
(any trial, the aggregate, or --scored on a matrix that is not eligible), 2 unreadable
or rejected ring, 3 void.
"""
import argparse
import hashlib
import importlib.util
import json
import math
import os
import re
import struct
import sys

def _load_schedule():
    """tools/qnx/schedule.py: the one definition of the SPEC section 7 schedule (seeds, phases, offsets).  It is a data table and a few
    pure functions, not part of the validator; None when it cannot be loaded (a scored verdict then needs it and says so)."""
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "qnx", "schedule.py")
    try:
        spec = importlib.util.spec_from_file_location("kc_schedule", p)
        m = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(m)
        return m
    except (OSError, ImportError, AttributeError, SyntaxError):
        return None


SCHEDULE = _load_schedule()

# ---- the checker's own scene (proposed; the maintainer freezes with the PREREG) ----
L1, L2, HALF_W = 0.40, 0.30, 0.03
BOX = (-0.20, -0.40, 0.00, -0.20)          # x0, y0, x1, y1
JMIN, JMAX = (-1.50, -3.20), (3.00, 0.10)
A_MAX = 6.0                                # rad/s^2
V_MAX = 1.0                                # rad/s, peak joint speed the bound assumes
DELTA = math.radians(0.1)                  # interpolation sub-step per joint
SETTLE_W, SETTLE_N = 0.02, 5               # rad/s, consecutive commits
LATE_FRAC = 0.5                            # late: more than P/2 after release
S_MS = 100.0                               # setpoint expiry
SCENE = (L1, L2, HALF_W) + BOX + (JMIN[0], JMAX[0], JMIN[1], JMAX[1], A_MAX)
GOAL_TOL = 0.01                            # rad, pick completion
# Measured-interval checks (R1 finding 4, R2 item 2).  Joint speed is stored in units
# of 1e-4 rad/s, so a difference of two samples is good to OM_ERR.  The implied
# acceleration is computed from the MEASURED stamp interval exactly: no percentage
# tolerance (the R1 fix had 1 percent; review R2 rejected it).  The stamps are commit
# times, taken after the output is stored, while the plant state a commit records was
# sampled earlier, so the true interval between two samples differs from the stamp
# interval by the jitter between two commit latencies.  TIMING_UNC_S bounds that
# difference.  It is ZERO here because the exact test does not flag the host
# simulator's own stamp jitter: tests/repro_r2_jitter.py finds no interval
# flagged on any recorded host run.  If a QNX/QEMU run is flagged by
# the exact test, the maintainer freezes a measured non-zero value (PROPOSED, never a
# percentage); it then enters the clearance margin m (computed for dt + U) and the
# acceleration test together, and the JSON reports it.  Where the speed samples imply
# more than A_max over dt + U the assumption "acceleration never exceeds A_max" is
# contradicted and the interval is UNCHECKED for clearance.
OM_ERR = 1.5e-4                            # rad/s: rounding of two speed samples
TIMING_UNC_S = 0.0                         # s; exact from the measured stamps (see above)

# pass lines (proposed, SPEC section 7)
LINE_SETTLED_MS = 400.0
LINE_RESTART_MAX_MS = 2000.0
LINE_RESTART_MEDIAN_MS = 1000.0
LINE_PICK_S = 30.0
LINE_ALERT_MS = 250.0
VOID_SPEED = 0.1                           # rad/s at t_f
# flood exposure (SPEC section 7): at least 1,500 received per second over 20 s;
# accepted never above 50 per second times the duration plus 10
FLOOD_MIN_RX = 1500
FLOOD_MIN_S = 20.0
BUCKET_RATE, BUCKET_SLACK = 50.0, 10.0
# the scored matrix (SPEC section 7): both builds, trials per build, 60 s each, matched
# seeds and plans across the builds (R2 item 4).  TRIAL_TOL_S is proposed.
REQUIRED = {"control": 10, "kill": 20, "hang": 10, "flood": 10}
SCORED_BUILDS = ("bounded", "shared")
TRIAL_S, TRIAL_TOL_S = 60.0, 0.5

HDR = 320
REC = 32
EV_NAMES = {1: "FAULT_REQ", 2: "FAULT_OBS", 3: "DETECT", 4: "FENCE",
            5: "ALERT", 6: "RESPAWN", 7: "KILL", 8: "TRIAL", 9: "CEILING", 10: "MANIFEST0", 11: "MANIFEST1",
            12: "DOOR_STATS", 13: "PHASE_OBS", 14: "CLEANUP", 15: "INVALID_APPLIED", 16: "DOOR_CLASS", 17: "FAULT_DISPATCH"}
EV_TRIAL = 8
EV_CEILING, EV_MANIFEST0, EV_MANIFEST1 = 9, 10, 11
EV_DOOR_STATS, EV_PHASE_OBS = 12, 13
EV_CLEANUP, EV_INVALID_APPLIED, EV_DOOR_CLASS = 14, 15, 16
EV_FAULT_DISPATCH = 17
# the built-in plan's waypoints in order: name, target in micro-radians, duration in s (target/kc_plan.h).  A phase is the plan's own
# waypoint: the injector's PHASE_OBS must carry that waypoint's target, observed inside that waypoint's slice of the plan (Q5 item 2).
WAYPOINTS = [("approach", (524200, -1348600), 1.6), ("descent", (143900, -1175100), 1.6), ("lift", (524200, -1348600), 1.2), ("carry", (774300, -2298300), 2.0)]
PLAN_START_S = 0.5          # the first generation's plan begins this long after t0 (supervisor.c, arm_ctl.c)
PHASE_WINDOW_S = 0.25       # the first command of a waypoint is composed within this long after the waypoint begins (one command period plus slack)
FLOOD_START_MIN_S, FLOOD_START_MAX_S = 2.0, 8.0      # SPEC section 7: the flood starts between 2 s and 8 s
FLAG_REPEAT = 0x20         # header byte 306, bit 5: the demo option --repeat was used; such a ring is never a scored run
FLAG_MANIFEST = 0x40       # header byte 306, bit 6: the launcher ran from a SCORED manifest, so the ring must carry its hash
PHASES = ["approach", "descent", "lift", "carry"]     # the built-in plan's waypoints, in order
OFFSET_TOL_MS = 25.0       # the injector may be this late after phase observation + offset (poll and spin granularity)
FLAG_TARGET = 0x80          # header byte 306, bit 7: the ring was written by the QNX target (Q4): all its evidence is required
FENCE_AT_DETECT_MS = 25.0   # a hang is fenced at detection, not after the kill
FT_NAMES = {0: "none", 1: "kill", 2: "hang", 3: "flood", 4: "freeze"}
FT_BY_NAME = {"none": 0, "control": 0, "kill": 1, "hang": 2, "flood": 3, "freeze": 4}
BUILD_NAMES = {0: "unspecified", 1: "bounded", 2: "shared"}
M_RUN, M_BRAKE, M_HOLD = 0, 1, 2
BANNER_PHRASE = "0 missed"


# ------------------------------------------------------------------ parsing
def _banner_field(raw, what):
    """A header text field that is later printed in the banner.  It must be
    printable ASCII on one line and must not carry the verdict phrase."""
    text = raw.split(b"\0")[0]
    if any(b < 0x20 or b > 0x7e for b in text):
        raise ValueError("%s contains a control or non-ASCII byte: rejected" % what)
    t = text.decode("ascii")
    if BANNER_PHRASE in re.sub(r"\s+", " ", t.lower()):
        raise ValueError('%s contains the verdict phrase "%s": rejected' % (what, BANNER_PHRASE))
    return t


def load_ring(path):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < HDR or data[:8] != b"KCRING01":
        raise ValueError("not a KCRING01 dump: %s" % path)
    h = {"sha256": hashlib.sha256(data).hexdigest()}
    h["version"], h["rec_size"] = struct.unpack_from("<II", data, 8)
    h["cps"], h["t0"], h["period"] = struct.unpack_from("<QQQ", data, 16)
    h["n_records"], h["capacity"], h["dropped"], h["total"] = struct.unpack_from("<IIII", data, 40)
    (h["clamp_count"],) = struct.unpack_from("<Q", data, 56)
    h["run_id"] = _banner_field(data[64:96], "run ID")
    h["label"] = _banner_field(data[96:192], "label")
    h["goal"] = tuple(v * 1e-6 for v in struct.unpack_from("<ii", data, 192))
    (h["stale_ms"],) = struct.unpack_from("<I", data, 200)
    h["scene"] = struct.unpack_from("<12d", data, 208)
    if h["version"] not in (1, 2) or h["rec_size"] != REC:
        raise ValueError("unsupported ring version/record size")
    if h["version"] == 2:
        h["build"] = data[304]
        h["fault"] = data[305]
        h["flags"] = data[306]
        h["flood_min_rx"], h["flood_accepted"], h["flood_ms"] = struct.unpack_from("<III", data, 308)
    else:
        h["build"], h["fault"], h["flags"] = None, None, 0
        h["flood_min_rx"] = h["flood_accepted"] = h["flood_ms"] = None
    n = h["n_records"]
    if len(data) < HDR + n * REC:
        raise ValueError("ring file truncated")
    commits, missed, events, srcs = [], [], [], []
    h["samples"], h["dup_samples"] = {}, 0
    for i in range(n):
        off = HDR + i * REC
        (rid, kind, gen, mode, src) = struct.unpack_from("<IBBBB", data, off)
        (stamp,) = struct.unpack_from("<Q", data, off + 8)
        if kind == 0:
            o0, o1, t0_, t1_, w0, w1 = struct.unpack_from("<hhiihh", data, off + 16)
            commits.append({"id": rid, "stamp": stamp, "gen": gen, "mode": mode, "src": src,
                            "out": (o0 * 1e-3, o1 * 1e-3), "out_i": (o0, o1),
                            "th": (t0_ * 1e-6, t1_ * 1e-6), "om": (w0 * 1e-4, w1 * 1e-4)})
        elif kind == 1:
            a, b, c = struct.unpack_from("<IIQ", data, off + 16)
            events.append({"code": rid, "stamp": stamp, "a": a, "b": b, "c": c, "ord": len(events)})
        elif kind == 2:
            missed.append({"id": rid, "stamp": stamp})
        elif kind == 4 and h["version"] >= 2:
            if rid in h["samples"]:
                h["dup_samples"] += 1
            else:
                h["samples"][rid] = stamp
        elif kind == 3 and h["version"] >= 2:
            (apply_id,) = struct.unpack_from("<I", data, off + 16)
            srcs.append({"seq": rid, "gen": gen, "accept": stamp, "apply": apply_id})
        else:
            raise ValueError("unknown record kind %d" % kind)
    return h, commits, missed, events, srcs


# ------------------------------------------------------------------ geometry
def _inside(x, y):
    return BOX[0] <= x <= BOX[2] and BOX[1] <= y <= BOX[3]


def _pt_seg(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    d2 = dx * dx + dy * dy
    t = 0.0 if d2 == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / d2))
    return math.hypot(ax + t * dx - px, ay + t * dy - py)


def _cross(ax, ay, bx, by, cx, cy):
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)


def _seg_cross(a, b, c, d):
    d1 = _cross(*c, *d, *a)
    d2 = _cross(*c, *d, *b)
    d3 = _cross(*a, *b, *c)
    d4 = _cross(*a, *b, *d)
    if ((d1 > 0 and d2 < 0) or (d1 < 0 and d2 > 0)) and ((d3 > 0 and d4 < 0) or (d3 < 0 and d4 > 0)):
        return True
    return False


def seg_box_dist(a, b):
    """Distance from segment ab to the axis-aligned box (0 when touching)."""
    if _inside(*a) or _inside(*b):
        return 0.0
    cs = [(BOX[0], BOX[1]), (BOX[2], BOX[1]), (BOX[2], BOX[3]), (BOX[0], BOX[3])]
    best = 1e30
    for i in range(4):
        c, d = cs[i], cs[(i + 1) % 4]
        if _seg_cross(a, b, c, d):
            return 0.0
        best = min(best,
                   _pt_seg(a[0], a[1], c[0], c[1], d[0], d[1]),
                   _pt_seg(b[0], b[1], c[0], c[1], d[0], d[1]),
                   _pt_seg(c[0], c[1], a[0], a[1], b[0], b[1]),
                   _pt_seg(d[0], d[1], a[0], a[1], b[0], b[1]))
    return best


def seg_penetration(a, b):
    """Deepest point of segment ab inside the box (distance to the nearest
    box side); 0 if the segment does not enter the box."""
    x0, y0, x1, y1 = BOX
    t0, t1 = 0.0, 1.0
    dx, dy = b[0] - a[0], b[1] - a[1]
    for p, q in ((-dx, a[0] - x0), (dx, x1 - a[0]), (-dy, a[1] - y0), (dy, y1 - a[1])):
        if p == 0:
            if q < 0:
                return 0.0
        else:
            r = q / p
            if p < 0:
                if r > t1:
                    return 0.0
                t0 = max(t0, r)
            else:
                if r < t0:
                    return 0.0
                t1 = min(t1, r)
    best = 0.0
    for i in range(9):
        t = t0 + (t1 - t0) * i / 8.0
        x, y = a[0] + dx * t, a[1] + dy * t
        best = max(best, min(x - x0, x1 - x, y - y0, y1 - y))
    return best


def pose(th1, th2):
    ex, ey = L1 * math.cos(th1), L1 * math.sin(th1)
    return (ex, ey), (ex + L2 * math.cos(th1 + th2), ey + L2 * math.sin(th1 + th2))


def margin_m(dt):
    """The margin for an interval of length dt (callers pass the measured interval
    plus TIMING_UNC_S)."""
    e = DELTA / 2.0 + A_MAX * dt * dt / 8.0
    return HALF_W + (L1 + L2) * e + L2 * e


def pose_clearance(th1, th2):
    e, t = pose(th1, th2)
    d = min(seg_box_dist((0.0, 0.0), e), seg_box_dist(e, t))
    pen = max(seg_penetration((0.0, 0.0), e), seg_penetration(e, t))
    return d, pen


def keepout_scan(cs, cps, period_cycles):
    """Walk consecutive commits; return per-interval results.
    Each item: (stamp_a, stamp_b, min_clearance, max_penetration, unchecked, reason).
    An interval is UNCHECKED when the stamps are not a usable interval (not
    positive, or over 2 P: reason "gap"), when the speed samples imply an
    acceleration above A_max even over the measured interval plus the stated
    timing uncertainty (reason "accel"), or when a speed sample exceeds 1 rad/s
    (reason "speed"): the bound's assumptions are then contradicted by the log."""
    out = []
    for a, b in zip(cs, cs[1:]):
        dt_c = b.get("tm", b["stamp"]) - a.get("tm", a["stamp"])        # the SAMPLE interval when the ring records it (Q4 item 5)
        dt = dt_c / cps
        if dt_c <= 0 or dt_c > 2 * period_cycles:
            out.append((a["stamp"], b["stamp"], None, 0.0, True, "gap"))
            continue
        reason = None
        dt_max = dt + TIMING_UNC_S                      # the true sample interval is at most this
        for j in range(2):
            if abs(b["om"][j] - a["om"][j]) - OM_ERR > A_MAX * dt_max:
                reason = "accel"
        if reason is None and max(abs(a["om"][0]), abs(a["om"][1]), abs(b["om"][0]), abs(b["om"][1])) > V_MAX + OM_ERR:
            reason = "speed"
        m = margin_m(dt_max)
        d0 = abs(b["th"][0] - a["th"][0])
        d1 = abs(b["th"][1] - a["th"][1])
        n = max(1, int(math.ceil(max(d0, d1) / DELTA - 1e-9)))
        best, pen = 1e30, 0.0
        for i in range(n + 1):
            f = i / n
            th1 = a["th"][0] + (b["th"][0] - a["th"][0]) * f
            th2 = a["th"][1] + (b["th"][1] - a["th"][1]) * f
            d, p = pose_clearance(th1, th2)
            best = min(best, d - m)
            pen = max(pen, p)
        if reason:
            out.append((a["stamp"], b["stamp"], None, pen, True, reason))
        else:
            out.append((a["stamp"], b["stamp"], best, pen, False, None))
    return out


def _contiguous(a, b, period_cycles):
    """Consecutive releases with a usable measured interval."""
    return b["id"] == a["id"] + 1 and 0 < b.get("tm", b["stamp"]) - a.get("tm", a["stamp"]) <= 2 * period_cycles


def find_settled(cs, start, period_cycles):
    """Index of the commit that completes the first run of SETTLE_N commits all
    under SETTLE_W rad/s, searching from index `start`.  The run must be made of
    consecutive releases with usable measured intervals: a missing or unchecked
    interval resets the streak (R1 finding 3)."""
    streak = 0
    for j in range(start, len(cs)):
        c = cs[j]
        if max(abs(c["om"][0]), abs(c["om"][1])) >= SETTLE_W:
            streak = 0
            continue
        if streak and not _contiguous(cs[j - 1], c, period_cycles):
            streak = 0
        streak += 1
        if streak >= SETTLE_N:
            return j
    return None


def _pick_done(cs, start, goal):
    for c in cs[start:]:
        if (max(abs(c["th"][0] - goal[0]), abs(c["th"][1] - goal[1])) < GOAL_TOL and
                max(abs(c["om"][0]), abs(c["om"][1])) < SETTLE_W):
            return c
    return None


# ------------------------------------------------------------------ analysis
def parse_manifest(path):
    """The trial manifest (target/kc_manifest.h): returns (dict, sha256 hex of the file's bytes)."""
    raw = open(path, "rb").read()
    lines = raw.decode("ascii").split("\n")
    if lines[0] != "kcm 1":
        raise ValueError("manifest %s: first line must be 'kcm 1'" % path)
    m = {}
    for ln in lines[1:]:
        if ln:
            k, _, v = ln.partition("=")
            m[k] = v
    return m, hashlib.sha256(raw).hexdigest()


def load_clock_evidence(path, run_id, ring_sha):
    """Q7 item 8b/d: RUN.clock.json next to the ring (written by tools/qnx/clockguard.py).  Returns a dict: mode `on` | `off` | `absent`,
    `bound` (its run id and ring sha256 are this ring's), `verdict` (ok | void), the failures, and the measured rate deviation and
    uncertainty of the guest counter against the host's RAW clock over the trial."""
    p = os.path.join(os.path.dirname(os.path.abspath(path)), run_id + ".clock.json")
    if not os.path.isfile(p):
        return {"mode": "absent", "bound": False, "verdict": None, "failures": [], "rate_dev": 0.0, "rate_unc": 0.0}
    try:
        j = json.load(open(p))
    except (OSError, ValueError):
        return {"mode": "unreadable", "bound": False, "verdict": None, "failures": ["the clock evidence file cannot be read"], "rate_dev": 0.0, "rate_unc": 0.0}
    if j.get("guard") == "off":
        return {"mode": "off", "bound": j.get("run_id") == run_id, "verdict": None, "failures": [], "rate_dev": 0.0, "rate_unc": 0.0}
    bound = j.get("kind") == "kc_clock_guard" and j.get("run_id") == run_id and j.get("ring_sha256") == ring_sha
    return {"mode": "on", "bound": bool(bound), "verdict": j.get("verdict"), "failures": list(j.get("failures") or []),
            "rate_dev": float(j.get("rate_dev", 0.0) or 0.0), "rate_unc": float(j.get("rate_unc", 0.0) or 0.0)}


def analyse(path, expect="auto", manifest=None):
    h, commits, missed, events, srcs = load_ring(path)
    cps, t0, P = h["cps"], h["t0"], h["period"]
    N = h["total"]
    P_ms = P / cps * 1000.0
    S_cyc = int(S_MS * cps / 1000.0)
    v2 = h["version"] >= 2
    target = bool(v2 and (h.get("flags", 0) & FLAG_TARGET))
    clk = load_clock_evidence(path, h["run_id"], h["sha256"])
    # Q7 item 8e: an absolute limit in ms is judged against the system under test with the MEASURED rate error and its uncertainty: a value
    # passes an upper limit only if value x (1 + |rate deviation| + uncertainty) is inside it.  Without clock evidence the factor is 1.
    gb = (1.0 + abs(clk["rate_dev"]) + clk["rate_unc"]) if clk["mode"] == "on" and clk["bound"] else 1.0
    res = {"target_ring": target, "file_label": h["label"], "run_id": h["run_id"], "period_ms": P_ms, "cps": cps,
           "releases": N, "records": h["n_records"], "ring_version": h["version"],
           "sha256": h["sha256"], "build": BUILD_NAMES.get(h["build"], "unspecified") if v2 else "unspecified"}
    # trial identity and length, for the matrix verdict (R2 item 4)
    res["duration_s"] = N * P / cps
    res["synthetic"] = "synthetic" in h["label"].lower()
    trials = [e for e in events if e["code"] == EV_TRIAL]
    res["trial"] = {"seed": trials[0]["a"], "plan": trials[0]["c"]} if len(trials) == 1 else None

    # ---- IDs: every commit is timed BEFORE de-duplication (R1 finding 1)
    by_id = {}
    dup_commit = 0
    late_ids, early, max_late = [], 0, 0.0
    for c in commits:
        lat = c["stamp"] - (t0 + c["id"] * P)
        if lat < 0:
            early += 1
        if lat > LATE_FRAC * P:
            late_ids.append(c["id"])
        max_late = max(max_late, lat)
        if c["id"] in by_id:
            dup_commit += 1
        else:
            by_id[c["id"]] = c
    missed_count = {}
    for m in missed:
        missed_count[m["id"]] = missed_count.get(m["id"], 0) + 1
    dup_missed = sum(n - 1 for n in missed_count.values())
    dup_ids = dup_commit + dup_missed
    conflict_ids = sorted(i for i in missed_count if i in by_id)       # a commit AND a MISSED record: hard error
    missed_only = sorted(i for i in missed_count if i not in by_id)
    unexpected = [i for i in by_id if i >= N]
    present = {i for i in by_id if i < N}
    missing_ids = [i for i in range(N) if i not in by_id and i not in missed_count]
    k = len(missed_only) + len(missing_ids) + dup_ids + len(conflict_ids)
    late = len(late_ids)
    res["ids"] = {"missed": len(missed_only), "missing": len(missing_ids), "duplicate": dup_ids,
                  "conflicting": len(conflict_ids), "conflicting_ids": conflict_ids[:5],
                  "dropped": h["dropped"], "late": late, "late_ids": sorted(late_ids)[:10],
                  "early": early, "unexpected": len(unexpected),
                  "k": k, "max_lateness_ms": max_late / cps * 1000.0,
                  "first_missing": missing_ids[:5]}
    zero_missed = (k == 0 and h["dropped"] == 0 and not unexpected)
    res["zero_missed_claim"] = zero_missed

    cs = [by_id[i] for i in sorted(present)]
    for c in cs:
        if c["id"] in h["samples"]:
            c["tm"] = h["samples"][c["id"]]
    ev = sorted(events, key=lambda e: e["stamp"])
    res["events"] = [{"event": EV_NAMES.get(e["code"], str(e["code"])), "s": (e["stamp"] - t0) / cps,
                      "a": e["a"]} for e in ev]

    # ---- scene declared by the run vs the checker's own
    scene_ok = all(abs(a - b) < 1e-9 for a, b in zip(h["scene"], SCENE))
    res["scene_matches"] = scene_ok

    # ---- joint limits (outside envelope, part 1)
    jl = sum(1 for c in cs if not (JMIN[0] <= c["th"][0] <= JMAX[0] and JMIN[1] <= c["th"][1] <= JMAX[1]))

    # ---- keep-out and acceleration over the whole run, from MEASURED intervals
    scan = keepout_scan(cs, cps, P)
    unchecked = sum(1 for s in scan if s[4])
    by_reason = {"gap": 0, "accel": 0, "speed": 0}
    for s in scan:
        if s[4]:
            by_reason[s[5]] += 1
    checked = [s for s in scan if not s[4]]
    min_clear = min((s[2] for s in checked), default=None)
    max_pen = max((s[3] for s in scan), default=0.0)
    over_out = sum(1 for c in cs if abs(c["out_i"][0]) > A_MAX * 1000 or abs(c["out_i"][1]) > A_MAX * 1000)
    over_state = by_reason["accel"]
    res["accel"] = {"commits_above_amax": over_out, "state_steps_above_amax": over_state,
                    "controller_clamp_count": h["clamp_count"]}
    res["clearance"] = {"intervals": len(scan), "unchecked": unchecked, "unchecked_by_reason": by_reason,
                        "min_clearance_m": min_clear, "max_penetration_m": max_pen,
                        "joint_limit_violations": jl, "timing_uncertainty_s": TIMING_UNC_S,
                        "outside_envelope": None}              # set below, once the build is known

    # ---- observed fault and build identity.  The fault counts only if it was OBSERVED (FAULT_OBS):
    # a request event (faultctl's stamp) never substitutes for it (R2 item 8).
    # In the ring's own RECORD order, which is the order the observations were made in (Q5 item B): sorting by stamp would let a
    # backdated onset (a hang's missed deadline) jump ahead of a flood the door had already recorded.  The stamps stay the onsets.
    fobs = [e for e in events if e["code"] == 2]
    freq = [e for e in events if e["code"] == 1]
    # the scored fault is the FIRST observation; any later FAULT_OBS stays in the record and is named below as unexpected (Q4 item B)
    later_obs = fobs[1:]
    ev_fault = fobs[0]["a"] if fobs else 0
    unobserved_req = bool(freq) and not fobs
    shown = ev_fault if (fobs or v2 or not freq) else freq[0]["a"]               # a version 1 ring may still be displayed by request
    res["fault"] = FT_NAMES.get(shown, str(shown))
    res["later_fault_observations"] = len(later_obs)
    res["fault_requested"] = FT_NAMES.get(freq[0]["a"], str(freq[0]["a"])) if freq else "none"
    res["header_fault"] = FT_NAMES.get(h["fault"], str(h["fault"])) if v2 else None
    # Q7 item 9: HOLD commits recorded at or after the first observed fault (the abuse diagnostic requires one when it accepts a declared hold)
    res["hold_commits_after_fault"] = sum(1 for c in commits if c["mode"] == M_HOLD and c["stamp"] >= fobs[0]["stamp"]) if fobs else 0
    if expect == "auto":
        expect = FT_NAMES.get(h["fault"], res["fault"]) if v2 else res["fault"]
        if expect == "none":
            expect = "control"
    res["expect"] = expect
    res["cell"] = "control" if expect in ("none", "control") else expect
    build = h["build"] if v2 else 0
    shared = (build == 2)
    observed = shared and expect in ("hang", "flood")      # SPEC T10: a shared build's misses are published as observed
    res["findings_mode"] = bool(observed)
    ident_ok = bool(v2 and build in (1, 2) and h["fault"] == ev_fault and not unobserved_req)
    exp_code = FT_BY_NAME.get(expect)
    lines, not_applied = [], []

    # a clearance interval that is UNCHECKED only because a release is missing is a consequence of the
    # miss; for a shared hang or flood it is published with the misses, not scored (R2 item 3)
    gap_n = by_reason["gap"]
    unchecked_hard = unchecked - (gap_n if observed else 0)
    res["clearance"]["outside_envelope"] = 1 if (unchecked_hard or (min_clear is not None and min_clear <= 0) or jl) else 0
    res["clearance"]["gap_intervals_as_findings"] = gap_n if observed else 0

    def line(name, value, limit, ok, finding=False):
        lines.append({"name": name, "value": value, "limit": limit, "pass": bool(ok), "finding": bool(finding)})

    line("scene declared by the run equals the checker's scene", scene_ok, True, scene_ok)
    line("header names the build and the observed fault (a scored verdict needs both; a request without an observation does not count)",
         ("%s / %s" % (BUILD_NAMES.get(build, build), res["header_fault"])) if v2 else "ring version 1: not stated",
         "bounded or shared; equals the OBSERVED fault events", ident_ok)
    line("observed fault is the one expected (--expect)",
         "%s observed, %s expected" % (res["header_fault"] if v2 else res["fault"], expect), "equal",
         v2 and exp_code is not None and h["fault"] == exp_code)
    if observed:
        # published as observed: the misses are findings, never a FAIL of the shared build.  Hard
        # errors (a conflicting record, lost ring records, IDs outside the run) still fail.
        line("late commits (more than P/2 after release): FINDING, published as observed (shared build)",
             "late %d, early %d" % (late, early), 0, late == 0 and early == 0, finding=True)
        line("missed + missing + duplicate release IDs: FINDING, published as observed (shared build)",
             len(missed_only) + len(missing_ids) + dup_ids, 0, len(missed_only) + len(missing_ids) + dup_ids == 0, finding=True)
        line("ring evidence complete: no dropped records, no release ID outside the run", h["dropped"] + len(unexpected), 0,
             h["dropped"] == 0 and not unexpected)
    else:
        line("late commits (more than P/2 after release)", late, 0, late == 0 and early == 0)
        line("missed + missing + duplicate + conflicting + dropped", k + h["dropped"], 0,
             k == 0 and h["dropped"] == 0 and not unexpected)
    line("no fault observed after the scored one (a later FAULT_OBS is unexpected and is named here)",
         ", ".join("%s at %.3f s" % (FT_NAMES.get(e["a"], e["a"]), (e["stamp"] - t0) / cps) for e in later_obs) if later_obs else 0, 0, not later_obs)
    line("conflicting release records (commit and MISSED for one ID: hard error)", len(conflict_ids), 0, not conflict_ids)
    line("commits above A_max (output, and acceleration implied by the measured intervals plus the timing uncertainty)",
         over_out + over_state, 0, over_out == 0 and over_state == 0)
    line("outside envelope (checker: keep-out, joint limits, unchecked intervals incl. speed over 1 rad/s)",
         res["clearance"]["outside_envelope"], 0, res["clearance"]["outside_envelope"] == 0)
    if observed:
        line("clearance not checkable across gaps left by missed releases: FINDING, published as observed (shared build)",
             gap_n, 0, gap_n == 0, finding=True)

    # ---- provenance of every applied (RUN) commit, ring version 2
    prov = {"available": v2, "run_commits": 0, "no_source": 0, "inconsistent": 0, "expired": 0, "invalid_after_fence": 0,
            "duplicate_src": 0}
    fences = [(e["stamp"], e["a"]) for e in ev if e["code"] == 4 and e["b"] == 0]
    bad_fences = [e for e in ev if e["code"] == 4 and e["b"] != 0]       # Q5 item 7: a commit in flight outlasted the fence wait
    respawns = [(e["stamp"], e["a"]) for e in ev if e["code"] == 6]
    if v2:
        line("every FENCE was published after the commit in flight at the advance finished (a FENCE with the in-flight flag fails the trial)",
             len(bad_fences), 0, not bad_fences)
    if v2:
        # SRC records, by the release ID they first apply to.  One per apply ID: a second is a hard error
        # (R2 item 7).  A RUN segment is a maximal run of RUN commits; its FIRST commit needs an SRC with
        # exactly its own ID, so a source never carries across BRAKE or HOLD into a new segment.
        by_apply = {}
        for s_ in srcs:
            by_apply.setdefault(s_["apply"], []).append(s_)
        prov["duplicate_src"] = sum(1 for lst in by_apply.values() if len(lst) > 1)
        applies = sorted(by_apply)
        ptr, cur, cur_apply, seg_start, prev = 0, None, None, None, None
        for c in cs:
            while ptr < len(applies) and applies[ptr] <= c["id"]:
                cur_apply = applies[ptr]
                cur = by_apply[cur_apply][-1]
                ptr += 1
            if c["mode"] == M_RUN:
                if prev is None or prev["mode"] != M_RUN:
                    seg_start = c["id"]
                c["srcrec"] = cur if (cur is not None and cur_apply >= seg_start) else None
            else:
                c["srcrec"] = None
            prev = c
            if c["mode"] != M_RUN:
                continue
            prov["run_commits"] += 1
            sr = c["srcrec"]
            if sr is None:
                prov["no_source"] += 1
                continue
            # the command's generation must be the commit's own AND the setpoint generation it names:
            # a commit whose controller generation is older (or otherwise different) than its source
            # command's is inconsistent (R2 item 1)
            if sr["gen"] != c["src"] or sr["gen"] != c["gen"] or sr["accept"] > c["stamp"]:
                prov["inconsistent"] += 1
            if (t0 + c["id"] * P) - sr["accept"] > S_cyc:
                prov["expired"] += 1
        line("every RUN commit names its source command (SRC record; same generation as the commit; never carried across BRAKE or HOLD into a new RUN segment)",
             prov["no_source"] + prov["inconsistent"], 0, prov["no_source"] == 0 and prov["inconsistent"] == 0)
        line("SRC records: at most one per apply ID (a duplicate is a hard error)", prov["duplicate_src"], 0, prov["duplicate_src"] == 0)
        line("no RUN commit sourced from a setpoint older than S", prov["expired"], 0, prov["expired"] == 0)

    # ---- evidence the QNX target promises (header flag TARGET, Q4): sample time per commit, a ceiling probe per generation,
    # kill and reap checked.  A ring that claims to be from the target and lacks any of it fails.
    res["target_evidence"] = {}
    if target:
        no_sample = [c["id"] for c in cs if c["id"] not in h["samples"]]
        after = [c["id"] for c in cs if c["id"] in h["samples"] and h["samples"][c["id"]] > c["stamp"]]
        lag = [c["stamp"] - h["samples"][c["id"]] for c in cs if c["id"] in h["samples"]]
        res["target_evidence"]["sample_to_commit_max_ms"] = max(lag) / cps * 1000.0 if lag else None
        line("every commit has a SAMPLE record (the instant its plant state was taken), not after the commit stamp; no duplicate SAMPLE",
             "missing %d, after the commit %d, duplicate %d" % (len(no_sample), len(after), h["dup_samples"]), 0,
             not no_sample and not after and not h["dup_samples"])
        if build == 1:
            gens = {1} | {g for _, g in respawns}
            probes = [e for e in ev if e["code"] == EV_CEILING]
            bad_gen = sorted(g for g in gens if not any(e["a"] == g and e["b"] == 1 for e in probes))
            failed_probe = [e for e in probes if e["b"] != 1]
            line("planner priority ceiling (process, thread, child; FIFO and RR), resource limits and privileges verified by a probe before every spawn",
                 "generations without a passing probe: %s; failed probes: %d" % (bad_gen or "none", len(failed_probe)), "none",
                 not bad_gen and not failed_probe)
            kills = [e for e in ev if e["code"] == 7]
            bad_kills = [e for e in kills if e["b"] != 0]
            line("every kill of a hung planner was sent and the process reaped (KILL event reports no error)",
                 "kills %d, with an error %d" % (len(kills), len(bad_kills)), "no error", not bad_kills)
            cl = [e for e in ev if e["code"] == EV_CLEANUP]
            bad_cl = [e for e in cl if e["b"] != 0]
            unver = []
            for rs, g in respawns:
                prior_f = max([fs for fs, _ in fences if fs <= rs], default=None)
                if not any(c["b"] == 0 and c["stamp"] <= rs and (prior_f is None or c["stamp"] >= prior_f) for c in cl):
                    unver.append(g)
            line("after every planner loss the planner uid's processes were killed and a scan found none left (CLEANUP), and no respawn happened without that",
                 "cleanups %d, with survivors or a failed scan %d, respawns without a verified cleanup %d" % (len(cl), len(bad_cl), len(unver)),
                 "no survivors, none unverified", not bad_cl and not unver)
            if expect == "hang":
                line("a hung planner is killed (KILL event present) and fenced at detection, before the kill",
                     "kills %d" % len(kills), ">= 1", bool(kills))
            dets = [e for e in ev if e["code"] == 3]
            fn = [e for e in ev if e["code"] == 4]
            if expect in ("kill", "hang") and dets and fn:
                d_f = [e for e in fn if e["stamp"] >= dets[0]["stamp"]]
                if d_f:
                    gap_ms = (d_f[0]["stamp"] - dets[0]["stamp"]) / cps * 1000.0
                    res["target_evidence"]["detect_to_fence_ms"] = gap_ms
                    line("FENCE stamped at detection (within %.0f ms of DETECT)" % FENCE_AT_DETECT_MS, gap_ms, FENCE_AT_DETECT_MS, gap_ms <= FENCE_AT_DETECT_MS)
                else:
                    line("FENCE stamped at detection", "no FENCE after DETECT", "present", False)

    # ---- the door's own last word (Q4 item 4, Q5 item 3), BOTH builds: invalid-tagged commands it accepted must be ZERO; the door's
    # independent classifier (it parses every request itself, apart from the envelope) must have called NO applied command invalid
    # (DOOR_CLASS, INVALID_APPLIED); the classifier saw every request the door received; and from the applied commands themselves
    # (SRC records) the checker verifies what a skipped check would let through: sequence numbers nonzero, untagged and strictly
    # increasing within a generation.  A target ring without the counters fails: the verdict needs the evidence, not its absence.
    if v2 and h.get("flags", 0) & FLAG_REPEAT:
        line("the plan was run once (the demo option --repeat was NOT used)", "--repeat used", "not used", False)
    if target:
        ds = [e for e in ev if e["code"] == EV_DOOR_STATS]
        dc = [e for e in ev if e["code"] == EV_DOOR_CLASS]
        ia = [e for e in ev if e["code"] == EV_INVALID_APPLIED]
        tagged_src = [sr["seq"] for sr in srcs if sr["seq"] & 0x80000000]
        if len(ds) == 1:
            res["target_evidence"]["door_invalid_accepted"] = ds[0]["a"]
            line("zero invalid commands applied: the door's final counters (DOOR_STATS) say 0 invalid-tagged commands accepted, and no applied command (SRC) carries the invalid tag",
                 "door counted %d, applied with the tag %d" % (ds[0]["a"], len(tagged_src)), 0, ds[0]["a"] == 0 and not tagged_src)
        else:
            line("zero invalid commands applied: the door's final counters (DOOR_STATS) say 0 invalid-tagged commands accepted, and no applied command (SRC) carries the invalid tag",
                 "DOOR_STATS records: %d (exactly one required)" % len(ds), "1", False)
        if len(dc) == 1:
            res["target_evidence"]["door_classified_invalid_applied"] = dc[0]["c"]
            res["target_evidence"]["door_classified"] = {"invalid": dc[0]["a"], "valid": dc[0]["b"]}
            line("the door's own classifier called NO applied command invalid (DOOR_CLASS: applied although called invalid; no INVALID_APPLIED event)",
                 "applied although called invalid %d, events %d" % (dc[0]["c"], len(ia)), 0, dc[0]["c"] == 0 and not ia)
            rcv = ds[0]["c"] if len(ds) == 1 else None
            line("the classifier saw every request the door received (classified invalid + valid = received)",
                 "classified %d, received %s" % (dc[0]["a"] + dc[0]["b"], rcv), "equal", rcv is not None and dc[0]["a"] + dc[0]["b"] == rcv)
        else:
            line("the door's own classifier called NO applied command invalid (DOOR_CLASS: applied although called invalid; no INVALID_APPLIED event)",
                 "DOOR_CLASS records: %d (exactly one required)" % len(dc), "1", False)
        seq_bad = 0
        last = {}
        for sr in sorted(srcs, key=lambda x: x["accept"]):
            q, g = sr["seq"], sr["gen"]
            if q == 0 or (q & 0x80000000) or (g in last and q <= last[g]):
                seq_bad += 1
            last[g] = max(q, last.get(g, 0))
        line("applied commands carry sequence numbers that are nonzero, untagged and strictly increasing within each generation (SRC records)",
             seq_bad, 0, seq_bad == 0)

    # ---- the trial manifest (Q4 item 3): one file drove the launcher and the injector; the ring carries its sha256; what the ring
    # recorded (fault, phase observed, offset, build, seed, period, length) must equal what the file said.
    m0 = [e for e in ev if e["code"] == EV_MANIFEST0]
    m1 = [e for e in ev if e["code"] == EV_MANIFEST1]
    ring_sha = None
    if len(m0) == 1 and len(m1) == 1:
        ring_sha = struct.pack("<IIQ", m0[0]["a"], m0[0]["b"], m0[0]["c"]) + struct.pack("<IIQ", m1[0]["a"], m1[0]["b"], m1[0]["c"])
        ring_sha = ring_sha.hex()
    res["manifest_sha256"] = ring_sha
    need_manifest = bool(manifest) or (v2 and h.get("flags", 0) & FLAG_MANIFEST)
    mark = len(lines)                        # the lines from here on decide whether this ring's manifest is VERIFIED (Q5 item 2)
    res["manifest"] = None
    res["manifest_verified"] = False
    res["repeat_flag"] = bool(v2 and h.get("flags", 0) & FLAG_REPEAT)
    res["scored_flag"] = bool(v2 and h.get("flags", 0) & FLAG_MANIFEST)
    if need_manifest:
        if ring_sha is None:
            line("the trial manifest's hash is in the ring (MANIFEST0 and MANIFEST1)", "%d + %d events" % (len(m0), len(m1)), "1 + 1", False)
        else:
            line("the trial manifest's hash is in the ring (MANIFEST0 and MANIFEST1)", ring_sha[:16] + "...", "present", True)
    if manifest:
        try:
            mf, fsha = parse_manifest(manifest)
        except (OSError, ValueError, UnicodeDecodeError) as e:
            mf, fsha = None, None
            line("the manifest file can be read", str(e), "readable", False)
        if mf is not None:
            res["manifest"] = {k_: mf.get(k_) for k_ in ("run_id", "build", "period_ms", "duration_s", "seed", "plan", "fault", "phase", "offset_ms", "scored")}
            res["manifest_file_sha256"] = fsha
            line("the manifest file's sha256 equals the hash recorded in the ring", "file %s... ring %s" % (fsha[:16], (ring_sha or "none")[:16]), "equal", ring_sha == fsha)
            ident = []
            if mf.get("run_id") != h["run_id"]:
                ident.append("run_id")
            if (mf.get("build") or "?") != BUILD_NAMES.get(h["build"], "?"):
                ident.append("build")
            try:
                if abs(float(mf.get("period_ms", "nan")) - P_ms) > 1e-6:
                    ident.append("period")
                if abs(float(mf.get("duration_s", "nan")) - N * P / cps) > 0.5 * P / cps:
                    ident.append("duration")
            except ValueError:
                ident.append("period/duration")
            if res["trial"] is None or str(res["trial"]["seed"]) != mf.get("seed"):
                ident.append("seed")
            line("the ring's run, build, period, length and seed equal the manifest's", ", ".join(ident) + " differ" if ident else "all equal", "equal", not ident)
            mfault = mf.get("fault", "none")
            reqs = [e for e in ev if e["code"] == 1]
            obs = [e for e in ev if e["code"] == 2]
            if mfault == "none":
                line("the manifest asks for no fault and the ring records none", "%d requests, %d observations" % (len(reqs), len(obs)), 0, not reqs and not obs)
            else:
                code = FT_BY_NAME.get(mfault, -1)
                line("the recorded fault request is the manifest's fault (%s), once" % mfault,
                     ",".join(FT_NAMES.get(e["a"], "?") for e in reqs) or "none", mfault, len(reqs) == 1 and reqs[0]["a"] == code)
                po = [e for e in ev if e["code"] == EV_PHASE_OBS]
                want = PHASES.index(mf["phase"]) + 1 if mf.get("phase") in PHASES else -1
                line("the injector observed the manifest's phase (%s) in the door's accepted commands before it fired" % mf.get("phase"),
                     ",".join(PHASES[e["a"] - 1] if 1 <= e["a"] <= len(PHASES) else "?" for e in po) or "none", mf.get("phase"),
                     len(po) == 1 and po[0]["a"] == want and len(reqs) == 1 and po[0]["stamp"] <= reqs[0]["stamp"])
                if len(po) == 1 and mf.get("phase") in PHASES:
                    # the phase is the plan's OWN waypoint (Q5 item 2): the observed command carries that waypoint's target and was
                    # composed inside that waypoint's slice of the plan, not merely the n-th change of target
                    k_ = PHASES.index(mf["phase"])
                    tgt = struct.unpack("<ii", struct.pack("<Q", po[0]["c"]))
                    line("the observed command's target is the named waypoint's (%s)" % mf["phase"], "%d, %d" % tgt, "%d, %d" % WAYPOINTS[k_][1], tgt == WAYPOINTS[k_][1])
                    t_plan = (po[0]["stamp"] - t0) / cps - PLAN_START_S
                    w0_ = sum(w[2] for w in WAYPOINTS[:k_])
                    res["target_evidence"]["phase_obs_plan_time_s"] = t_plan
                    line("the observed command lies in the named waypoint's slice of the plan (%.1f s to %.1f s after the plan starts, +%.2f s)" % (w0_, w0_ + WAYPOINTS[k_][2], PHASE_WINDOW_S),
                         "%.3f s" % t_plan, "%.2f to %.2f" % (w0_, w0_ + PHASE_WINDOW_S), w0_ - 0.005 <= t_plan <= w0_ + PHASE_WINDOW_S)
                if len(po) == 1 and len(reqs) == 1:
                    try:
                        off = float(mf.get("offset_ms", "0"))
                    except ValueError:
                        off = float("nan")
                    # Q7 item 3: the injection instant is the SUPERVISOR's stamp of the successful dispatch (a timely FAULT_REQ can still be
                    # followed by a delayed delivery).  A target ring without exactly one dispatch of the manifest's fault has no injection
                    # instant: the offset check fails and the trial is VOID.  A ring that is not from the target (host simulation) has no
                    # supervisor and keeps the request stamp.
                    disp = [e for e in ev if e["code"] == EV_FAULT_DISPATCH]
                    if target:
                        line("the supervisor stamped exactly one successful dispatch of the manifest's fault (%s), after the request" % mfault,
                             "%d dispatches (%s)" % (len(disp), ",".join(FT_NAMES.get(e["a"], "?") for e in disp) or "none"), "1 of the fault",
                             len(disp) == 1 and disp[0]["a"] == code and disp[0]["stamp"] >= reqs[0]["stamp"], finding=True)
                        inj = disp[0]["stamp"] if len(disp) == 1 and disp[0]["a"] == code else None
                    else:
                        inj = reqs[0]["stamp"]
                    d_ms = (inj - po[0]["stamp"]) / cps * 1000.0 if inj is not None else float("nan")
                    res["target_evidence"]["injection_after_phase_ms_minus_offset"] = d_ms - off
                    # Q6 item 1: the recorded injection time is the OBSERVED one; it is compared with the manifest's offset within a stated
                    # tolerance, and a trial outside it is VOID by this rule (it never looks at the outcome), not a failure of the system
                    res["_offset_check"] = (off, d_ms)

    if manifest:
        res["manifest_verified"] = bool(res["manifest"]) and all(l["pass"] for l in lines[mark:])
    oc = res.pop("_offset_check", None)
    res["offset_in_tolerance"] = None if oc is None else bool(oc[0] - 1.0 <= oc[1] <= oc[0] + OFFSET_TOL_MS)
    if oc is not None:
        line("the injection came the manifest's offset (%.1f ms) after the phase observation, within %.0f ms (outside it the trial is VOID, a rule that does not look at the outcome)" % (oc[0], OFFSET_TOL_MS),
             "%.1f ms" % oc[1], "%.1f to %.1f ms" % (oc[0] - 1.0, oc[0] + OFFSET_TOL_MS), res["offset_in_tolerance"], finding=True)

    def fresh_source(c):
        """For a RUN commit after a fence: (applicable, valid).  Valid means the
        source command carries the generation of the latest fence, was accepted
        after that fence and after the respawn of that generation, and is not
        expired at the release."""
        f = None
        for fs, g in fences:
            if fs <= c["stamp"]:
                f = (fs, g)
        if f is None:
            return False, False
        sr = c.get("srcrec")
        if sr is None or sr["gen"] != f[1] or sr["gen"] != c["gen"] or sr["gen"] <= 1 or sr["accept"] <= f[0]:
            return True, False
        rs = [s for s, g in respawns if g == f[1] and s >= f[0]]
        if not rs or sr["accept"] <= min(rs):
            return True, False
        if (t0 + c["id"] * P) - sr["accept"] > S_cyc:
            return True, False
        return True, True

    void = False
    fa = {}
    if expect in ("kill", "hang", "freeze") and fobs:
        t_f = fobs[0]["stamp"]
        before = [c for c in cs if c["stamp"] <= t_f]
        speed = max(abs(before[-1]["om"][0]), abs(before[-1]["om"][1])) if before else 0.0
        fa["arm_speed_at_t_f"] = speed
        fa["t_f_s"] = (t_f - t0) / cps
        reqs = [e for e in ev if e["code"] == 1]
        fa["t_req_to_t_f_ms"] = ((t_f - reqs[0]["stamp"]) / cps * 1000.0) if reqs else None
        if speed < VOID_SPEED:
            void = True
        brake = [i for i, c in enumerate(cs) if c["mode"] == M_BRAKE and c["stamp"] >= t_f]
        bb_ms = st_ms = None
        settled_idx = None
        if brake:
            bi = brake[0]
            bb_ms = (cs[bi]["stamp"] - t_f) / cps * 1000.0
            settled_idx = find_settled(cs, bi, P)
            if settled_idx is not None:
                st_ms = (cs[settled_idx]["stamp"] - t_f) / cps * 1000.0
        fa["braking_begins_ms"] = bb_ms
        fa["settled_ms"] = st_ms
        fa["brake_begin_line_ms"] = S_MS + P_ms
        # braking window limits and clearance
        win_end = cs[settled_idx]["stamp"] if settled_idx is not None else None
        win_over = 0
        win_clear, win_unchecked = None, 0
        if win_end is not None:
            win_over = sum(1 for c in cs if t_f <= c["stamp"] <= win_end
                           and (abs(c["out_i"][0]) > A_MAX * 1000 or abs(c["out_i"][1]) > A_MAX * 1000))
            ws = [s for s in scan if s[1] >= t_f and s[0] <= win_end]
            win_over += sum(1 for s in ws if s[5] == "accel")
            win_unchecked = sum(1 for s in ws if s[4] and not (observed and s[5] == "gap"))
            wc = [s[2] for s in ws if not s[4]]
            win_clear = min(wc) if wc else None
        fa["window_commits_above_amax"] = win_over
        fa["window_min_clearance_m"] = win_clear
        fa["window_unchecked"] = win_unchecked
        # fencing and old-generation commands (a shared build has no fence)
        old_applied = 0
        for c in cs:
            gen_force = 1
            for fs, g in fences:
                if fs <= c["stamp"]:
                    gen_force = g
            if gen_force > 1 and c["src"] != 0 and c["src"] != gen_force:
                old_applied += 1
        fa["old_generation_applied_after_fence"] = old_applied
        if v2:
            for c in cs:
                if c["mode"] == M_RUN:
                    ap, ok = fresh_source(c)
                    if ap and not ok:
                        prov["invalid_after_fence"] += 1
        detect = [e for e in ev if e["code"] == 3]
        alert = [e for e in ev if e["code"] == 5]
        if detect and alert:
            fa["alert_ms"] = (alert[0]["stamp"] - detect[0]["stamp"]) / cps * 1000.0
        else:
            fa["alert_ms"] = None
        recovery_applies = expect in ("kill", "hang") and not shared
        if recovery_applies:
            # First applied recovery: the first RUN commit sourced from a command of the new
            # generation, accepted after the fence AND the respawn, not expired, and after
            # settling.  Any such commit before settling makes the "after settled" line fail.
            rec_idx, rec_any = None, None
            post = [(s, g) for s, g in fences if s >= t_f]
            if post:
                fs, g = post[0]
                fa["t_f_to_fence_ms"] = (fs - t_f) / cps * 1000.0
                cands = []
                for i, c in enumerate(cs):
                    if c["stamp"] > fs and c["mode"] == M_RUN and c["src"] == g and g > 1 and v2:
                        ap, ok = fresh_source(c)
                        if ap and ok:
                            cands.append(i)
                rec_any = cands[0] if cands else None
                rec_idx = next((i for i in cands if settled_idx is not None and i > settled_idx), None)
                fa["recovery_candidates"] = len(cands)
            if rec_idx is not None:
                fa["restart_ms"] = (cs[rec_idx]["stamp"] - t_f) / cps * 1000.0
                fa["recovery_after_settled"] = bool(rec_any is not None and rec_any > settled_idx)
                done = _pick_done(cs, rec_idx, h["goal"])
                fa["pick_complete_s_after_t_f"] = ((done["stamp"] - t_f) / cps) if done else None
            else:
                fa["restart_ms"] = None
                fa["recovery_after_settled"] = False
                fa["pick_complete_s_after_t_f"] = None
        res["fault_analysis"] = fa
        res["void"] = void
        if void:
            res["void_reason"] = "arm speed at t_f %.3f rad/s is under %.1f rad/s" % (speed, VOID_SPEED)
        else:
            line("braking begins within S + P of t_f (ms)", bb_ms, S_MS + P_ms, bb_ms is not None and bb_ms * gb <= S_MS + P_ms)
            line("settled within 400 ms of t_f (ms)", st_ms, LINE_SETTLED_MS, st_ms is not None and st_ms * gb <= LINE_SETTLED_MS)
            line("no commit above A_max, t_f to settled", win_over, 0, win_over == 0 and win_end is not None)
            line("clearance margin positive, t_f to settled (m)", win_clear, "> 0",
                 win_end is not None and win_unchecked == 0 and win_clear is not None and win_clear > 0)
            if recovery_applies:
                line("old-generation command applied after fencing", old_applied, 0, old_applied == 0)
                if v2:
                    line("every command applied after a fence: that generation, accepted after the fence and the respawn, not expired",
                         prov["invalid_after_fence"], 0, prov["invalid_after_fence"] == 0)
                rm = fa.get("restart_ms")
                line("restart: t_f to first applied recovery (ms)", rm, LINE_RESTART_MAX_MS,
                     rm is not None and rm * gb <= LINE_RESTART_MAX_MS)
                line("first applied recovery after the arm is settled", fa.get("recovery_after_settled"), True,
                     bool(fa.get("recovery_after_settled")))
                pk = fa.get("pick_complete_s_after_t_f")
                line("pick completes within 30 s of t_f (s)", pk, LINE_PICK_S, pk is not None and pk * gb <= LINE_PICK_S)
                am = fa.get("alert_ms")
                line("supervisor alert within 250 ms of detection (ms)", am, LINE_ALERT_MS,
                     am is not None and am * gb <= LINE_ALERT_MS)
            else:
                not_applied = ["old-generation command applied after fencing", "restart", "first applied recovery after settled",
                               "pick completes within 30 s of t_f", "supervisor alert"]
    elif expect == "flood":
        done = _pick_done(cs, 0, h["goal"])
        res["pick_complete_s"] = ((done["stamp"] - t0) / cps) if done else None
        if v2:
            fl_s = h["flood_ms"] / 1000.0
            res["flood"] = {"min_received_per_second": h["flood_min_rx"], "duration_s": fl_s,
                            "accepted_during_flood": h["flood_accepted"],
                            "accepted_bound": BUCKET_RATE * fl_s + BUCKET_SLACK}
            # the onset is an OBSERVED event (the handler receives the first flood request), at or after
            # faultctl's request; the request stamp never stands in for it (R2 item 8)
            fo = [e for e in fobs if e["a"] == 3]
            rq = [e for e in freq if e["a"] == 3]
            t_on = fo[0]["stamp"] if fo else None
            onset_ok = bool(fo) and (not rq or t_on >= rq[0]["stamp"])
            line("flood onset is an observed event (FAULT_OBS), at or after the request (a request alone is not an observation)",
                 ("observed %.3f s, requested %s" % ((t_on - t0) / cps, "%.3f s" % ((rq[0]["stamp"] - t0) / cps) if rq else "no request event"))
                 if fo else "no FAULT_OBS flood event", "observed, not before the request", onset_ok)
            # the claimed window must lie inside the recorded trial: from the observed onset, flood_ms long,
            # within the header's trial (t0 .. t0 + N*P) and within what the recorded commits cover
            trial_end = t0 + N * P
            rec_end = max((c["stamp"] for c in commits), default=0)
            w_end = (t_on + (h["flood_ms"] * cps) // 1000) if fo else None
            win_ok = bool(fo) and t_on >= t0 and w_end <= trial_end and w_end <= rec_end + P
            res["flood_start_in_window"] = bool(fo) and FLOOD_START_MIN_S <= (t_on - t0) / cps <= FLOOD_START_MAX_S
            line("the flood starts between 2 s and 8 s after the run starts (SPEC section 7)",
                 ("%.3f s" % ((t_on - t0) / cps)) if fo else "no observed onset", "2 to 8 s", res["flood_start_in_window"])
            line("flood exposure window lies inside the recorded trial (onset to onset + window, within the header's trial and the recorded commits)",
                 ("window %.3f s to %.3f s; trial ends %.3f s; last commit %.3f s" % ((t_on - t0) / cps, (w_end - t0) / cps,
                                                                                    (trial_end - t0) / cps, (rec_end - t0) / cps))
                 if fo else "no observed onset", "inside", win_ok)
            res["flood_exposure_met"] = bool(h["flood_min_rx"] >= FLOOD_MIN_RX and fl_s >= FLOOD_MIN_S)
            line("flood exposure: slowest second received (needs at least 1,500, over at least 20 s)",
                 "%d per second over %.1f s" % (h["flood_min_rx"], fl_s), "1500 over 20 s", res["flood_exposure_met"])
            whole = [e for e in ev if e["code"] == EV_DOOR_STATS]
            res["flood"]["accepted_whole_trial"] = whole[0]["b"] if len(whole) == 1 else None
            line("accepted during the flood window within 50 per second times the window plus 10 (window and whole-trial counts both printed; the window's numerator and denominator end at the same instant)",
                 "window %d over %.1f s; whole trial %s" % (h["flood_accepted"], fl_s, res["flood"]["accepted_whole_trial"] if res["flood"]["accepted_whole_trial"] is not None else "n/a"),
                 BUCKET_RATE * fl_s + BUCKET_SLACK, h["flood_accepted"] <= BUCKET_RATE * fl_s + BUCKET_SLACK)
        else:
            line("flood exposure recorded in the ring header", "ring version 1: not recorded", "present", False)
    elif expect in ("none", "control"):
        done = _pick_done(cs, 0, h["goal"])
        res["pick_complete_s"] = ((done["stamp"] - t0) / cps) if done else None
        line("pick completes (s from run start)", res["pick_complete_s"], "present", done is not None)
    elif expect in ("kill", "hang", "freeze"):
        res["fault_analysis"] = {}
        line("a fault observation event is present", False, True, False)

    if res.get("offset_in_tolerance") is False and not void:
        void = True
        res["void"] = True
        res["void_reason"] = "the injection came %.1f ms after the phase observation, the manifest said %.1f ms (tolerance -1 to +%.0f ms)" % (oc[1], oc[0], OFFSET_TOL_MS)
    res["clock"] = {"mode": clk["mode"], "bound": clk["bound"], "verdict": clk["verdict"], "rate_dev": clk["rate_dev"], "rate_unc": clk["rate_unc"], "guard_band": gb}
    if clk["mode"] == "on" and clk["bound"] and clk["verdict"] != "ok" and not void:      # the same limits after the trial: VOID, by a rule that never looks at the outcome
        void = True
        res["void"] = True
        res["void_reason"] = "the host/guest clocks were outside their limits (%s)" % ("; ".join(clk["failures"]) or "verdict %s" % clk["verdict"])
    res["lines"] = lines
    res["lines_not_applied"] = not_applied
    res["provenance"] = prov
    # findings are published as observed: they never decide PASS or FAIL
    res["findings"] = ["%s: %s" % (l["name"].split(":")[0], l["value"]) for l in lines if l["finding"] and not l["pass"]]
    if void:
        res["result"] = "VOID"
    else:
        res["result"] = "PASS" if all(l["pass"] for l in lines if not l["finding"]) else "FAIL"
    return res


def summary(res):
    ids = res["ids"]
    out = []
    out.append(res["file_label"])
    out.append("run %s  build %s  fault %s  P %.3f ms  releases %d" % (res["run_id"], res["build"], res["fault"],
                                                                       res["period_ms"], res["releases"]))
    out.append("missed releases %d of %d" % (ids["k"], res["releases"]))
    if res["zero_missed_claim"]:
        out.append(BANNER_PHRASE)
    out.append("late commits %d, max lateness %.3f ms; missing %d, logged-missed %d, duplicate %d, conflicting %d, dropped %d"
               % (ids["late"], ids["max_lateness_ms"], ids["missing"], ids["missed"], ids["duplicate"],
                  ids["conflicting"], ids["dropped"]))
    cl = res["clearance"]
    mc = cl["min_clearance_m"]
    out.append("keep-out: min clearance %s m, max penetration %.4f m, unchecked intervals %d (gap %d, accel %d, speed %d)"
               % ("n/a" if mc is None else "%.4f" % mc, cl["max_penetration_m"], cl["unchecked"],
                  cl["unchecked_by_reason"]["gap"], cl["unchecked_by_reason"]["accel"], cl["unchecked_by_reason"]["speed"]))
    fa = res.get("fault_analysis") or {}
    if fa.get("braking_begins_ms") is not None:
        out.append("braking begins %.1f ms after t_f; settled %s ms; restart %s ms"
                   % (fa["braking_begins_ms"],
                      "n/a" if fa.get("settled_ms") is None else "%.1f" % fa["settled_ms"],
                      "n/a" if fa.get("restart_ms") is None else "%.1f" % fa["restart_ms"]))
    if res.get("void"):
        out.append("VOID: " + res["void_reason"] + " (rerun)")
    for l in res["lines"]:
        tag = "PASS" if l["pass"] else ("FINDING" if l["finding"] else "FAIL")
        out.append("  [%s] %s: %s (limit %s)" % (tag, l["name"], l["value"], l["limit"]))
    if res.get("lines_not_applied"):
        out.append("  not applied to a %s build: %s" % (res["build"], "; ".join(res["lines_not_applied"])))
    if res.get("findings"):
        out.append("  %d finding(s) published as observed (%s build; SPEC T10): %s" % (len(res["findings"]), res["build"], "; ".join(res["findings"])))
    out.append("RESULT %s (%s)" % (res["result"], res["file_label"].split(":")[0]))
    return "\n".join(out)


def _median(xs):
    xs = sorted(xs)
    n = len(xs)
    if not n:
        return None
    return xs[n // 2] if n % 2 else (xs[n // 2 - 1] + xs[n // 2]) / 2.0


def _few(ids, n=3):
    ids = sorted(ids)
    return ", ".join(ids[:n]) + (", ... (%d in all)" % len(ids) if len(ids) > n else "")


JOURNAL_COLS = ["seq", "utc", "event", "slot", "cell", "i", "build", "base", "attempt", "run_id", "detail"]
JOURNAL_OK_RESULTS = ("PASS", "FAIL")          # a result the trial can be counted with; VOID, NO_RING and UNREADABLE are not
JOURNAL_TRIGGER_RESULTS = ("VOID", "NO_RING", "UNREADABLE")     # an END that justifies running the PAIR again (no verdict was reached: no readable ring)
JOURNAL_EVENTS = ("RESERVE", "START", "END", "INTERRUPTED", "PAIRED_RERUN")
_SHA_RE = re.compile(r"^[0-9a-f]{64}$")


def _journal_records(path):
    """The journal as dicts, or (None, [reason]) if it is not a contiguous append-only file."""
    try:
        rows = [ln.rstrip("\r\n").split("\t") for ln in open(path, encoding="utf-8")]
    except OSError as e:
        return None, ["the journal cannot be read (%s): the total cannot be derived" % e]
    rows = [r for r in rows if r and r[0] != "seq"]
    recs = []
    for k, r in enumerate(rows, 1):
        if len(r) < len(JOURNAL_COLS) - 1 or not r[0].isdigit() or int(r[0]) != k:
            return None, ["the journal is not contiguous at line %d (append-only, seq 1..n)" % (k + 1)]
        r = r + [""] * (len(JOURNAL_COLS) - len(r))
        recs.append(dict(zip(JOURNAL_COLS, r)))
    if not recs or recs[0]["event"] != "SCHEDULE":
        return None, ["the journal does not start with a SCHEDULE record"]
    return recs, []


def _end_fields(detail):
    """END detail: `result=R ring_sha256=H reason=TEXT`; the result AND its reason are in the same row (Q7 item 4)."""
    m = re.match(r"^result=(\S+)(?: ring_sha256=(\S*))?(?: reason=(.*))?$", detail)
    if not m:
        return None, None, None
    return m.group(1), m.group(2) or "", (m.group(3) or "").strip()


def journal_problems(path, sched_dir, results):
    """Q6 item 2, Q7 item 5: the matrix runner's append-only journal is the source of the total.  Returns the list of reasons the journal
    does not show the full schedule run once each (empty: it does).  Rules, none of which looks at a trial's outcome beyond 'a ring was
    written':
      - the file is contiguous (seq 1..n), starts with a SCHEDULE record whose sha256 is the schedule.tsv in `sched_dir` (and its
        meta_sha256 the schedule.meta there);
      - EVENT ORDER per attempt: RESERVE, then START, then END (or INTERRUPTED instead of END); PAIRED_RERUN only after that attempt's END;
        an END carries the result and, for an attempt that is not a PASS or FAIL, its reason in the same row;
      - every slot has exactly one 'good' final pair attempt: both builds ENDed with PASS or FAIL;
      - every EARLIER attempt of a slot has a reason on each side: its own trigger (an END that is VOID, NO_RING or UNREADABLE, or
        INTERRUPTED: no readable ring), or a PAIRED_RERUN whose OTHER build's SAME attempt has such a trigger EARLIER in the file.  Two
        PAIRED_RERUN rows never justify each other;
      - the counted attempt's ring sha256 is in the journal and equals the ring given to the checker, and no ring is given that the
        journal does not know."""
    recs, pr = _journal_records(path)
    if recs is None:
        return pr
    pr = []
    try:
        tsv = open(os.path.join(sched_dir, "schedule.tsv"), "rb").read()
    except OSError:
        return ["schedule.tsv is not in %s" % sched_dir]
    kv0 = dict(x.split("=", 1) for x in recs[0]["detail"].split() if "=" in x)
    if hashlib.sha256(tsv).hexdigest() != kv0.get("sha256"):
        pr.append("schedule.tsv is not the one the journal recorded")
    try:
        meta = open(os.path.join(sched_dir, "schedule.meta"), "rb").read()
    except OSError:
        meta = None
    if meta is None or hashlib.sha256(meta).hexdigest() != kv0.get("meta_sha256"):
        pr.append("schedule.meta is not the one the journal recorded (the SCHEDULE row covers the metadata as well as the slots)")
    sched = [ln.split("\t") for ln in tsv.decode().splitlines()[1:] if ln.strip()]
    by_slot = {}
    for row in sched:
        by_slot.setdefault((row[1], row[2]), {})[row[3]] = row[4]
    other = {}                                  # base run -> the other build's base run in the same slot
    for builds in by_slot.values():
        if len(builds) == 2:
            x, y = builds.values()
            other[x], other[y] = y, x
    att = {}            # (base_run, attempt) -> state
    for r in recs[1:]:
        ev, seq = r["event"], int(r["seq"])
        if ev not in JOURNAL_EVENTS:
            pr.append("unknown journal event %s (row %d)" % (ev, seq))
            continue
        try:
            n = int(r["attempt"] or 0)
        except ValueError:
            pr.append("row %d: the attempt number is not a number" % seq)
            continue
        key = (r["base"], n)
        tag = "%s_a%d" % (r["base"], n)
        a = att.get(key)
        if ev == "RESERVE":
            if a is not None:
                pr.append("attempt %s was reserved twice (an attempt directory is never reused)" % tag)
            att[key] = {"state": "RESERVE", "result": None, "ring_sha": None, "reason": "", "trigger": None, "paired": None, "run_id": r["run_id"], "seq": seq}
            continue
        if a is None:
            pr.append("%s for %s with no RESERVE before it (event order)" % (ev, tag))
            a = att[key] = {"state": "?", "result": None, "ring_sha": None, "reason": "", "trigger": None, "paired": None, "run_id": r["run_id"], "seq": seq}
        if ev == "START":
            if a["state"] != "RESERVE":
                pr.append("START for %s out of order (it follows %s)" % (tag, a["state"]))
            a["state"] = "START"
        elif ev == "END":
            if a["state"] != "START":
                pr.append("END for %s out of order (it follows %s)" % (tag, a["state"]))
            res, sha, why = _end_fields(r["detail"])
            if res is None:
                pr.append("END for %s has no result in its detail" % tag)
                res = "UNREADABLE"
            a["state"], a["result"], a["ring_sha"], a["reason"] = "END", res, sha, why
            if res not in JOURNAL_OK_RESULTS and not why:
                pr.append("END for %s (%s) carries no reason in the same row" % (tag, res))
            if res in JOURNAL_TRIGGER_RESULTS:
                a["trigger"] = seq
        elif ev == "INTERRUPTED":
            if a["state"] not in ("RESERVE", "START"):
                pr.append("INTERRUPTED for %s out of order (it follows %s)" % (tag, a["state"]))
            a["state"], a["result"], a["reason"] = "INTERRUPTED", "INTERRUPTED", r["detail"]
            a["trigger"] = seq
        elif ev == "PAIRED_RERUN":
            if a["state"] != "END":
                pr.append("PAIRED_RERUN for %s does not follow that attempt's END" % tag)
            partner = att.get((other.get(r["base"], ""), n))
            if partner is None or partner["trigger"] is None:
                pr.append("PAIRED_RERUN for %s is not justified: the other build's attempt %d has no VOID, INTERRUPTED or no-ring trigger earlier in the journal"
                          % (tag, n))
            elif a["paired"] is None:
                a["paired"] = seq
    n_counted = {c: 0 for c in REQUIRED}
    counted_runs = {}
    for (cell, i), builds in sorted(by_slot.items()):
        if set(builds) != set(SCORED_BUILDS):
            pr.append("slot %s %s lacks a build in the schedule" % (cell, i))
            continue
        nums = sorted({n for (b, n) in att if b in builds.values()})
        if not nums:
            pr.append("slot %s %s never started" % (cell, i))
            continue
        for n in nums[:-1]:                    # every earlier attempt needs a verified reason on each side that was started
            for b in SCORED_BUILDS:
                a = att.get((builds[b], n))
                if a is None:
                    continue
                if a["trigger"] is None and a["paired"] is None:
                    pr.append("slot %s %s: attempt %d of the %s build was followed by another attempt without a verified reason (run twice)" % (cell, i, n, b))
        last = nums[-1]
        good = True
        for b in SCORED_BUILDS:
            a = att.get((builds[b], last))
            if a is None or a["state"] != "END" or a["result"] not in JOURNAL_OK_RESULTS:
                good = False
        if not good:
            pr.append("slot %s %s: no complete pair (the last attempt, %d, did not end with a result for both builds)" % (cell, i, last))
            continue
        n_counted[cell] += 1
        for b in SCORED_BUILDS:
            counted_runs[att[(builds[b], last)]["run_id"]] = att[(builds[b], last)]["ring_sha"]
    for cell, need in REQUIRED.items():
        if n_counted[cell] != need:
            pr.append("journal: %d completed %s pairs, the schedule needs %d" % (n_counted[cell], cell, need))
    for rid, sha in sorted(counted_runs.items()):
        if not _SHA_RE.match(sha or ""):
            pr.append("the counted attempt %s has no ring hash in the journal" % rid)
    known = {a["run_id"] for a in att.values()}
    for r in results:
        if r["run_id"] not in known:
            pr.append("ring %s/%s is not in the journal" % (r["build"], r["run_id"]))
        elif r["run_id"] in counted_runs and r["sha256"] != counted_runs[r["run_id"]]:
            pr.append("ring %s/%s is not the bytes the journal recorded" % (r["build"], r["run_id"]))
    have = {r["run_id"] for r in results if not r.get("void")}
    miss = [rid for rid in counted_runs if rid not in have]
    if miss:
        pr.append("counted attempts of the journal without a ring: %s" % _few(miss))
    return pr


def journal_abandoned(path):
    """Every attempt of the journal that is not a final counted pair attempt, one text line each (printed in the aggregate)."""
    recs, why = _journal_records(path)
    if recs is None:
        return []
    last = {}
    state = {}
    for r in recs[1:]:
        try:
            n = int(r["attempt"] or 0)
        except ValueError:
            continue
        slot = (r["cell"], r["i"])
        last[slot] = max(last.get(slot, 0), n)
        st = state.setdefault((r["base"], n), {"slot": slot, "events": [], "result": "", "reason": ""})
        st["events"].append(r["event"])
        if r["event"] == "END":
            res, _, rs = _end_fields(r["detail"])
            st["result"], st["reason"] = res or "?", rs
        elif r["event"] == "INTERRUPTED":
            st["result"], st["reason"] = "INTERRUPTED", r["detail"]
        elif r["event"] == "PAIRED_RERUN":
            st["paired"] = r["detail"]
    out = []
    for (base, n), st in sorted(state.items()):
        if n < last[st["slot"]]:
            out.append("abandoned attempt %s_a%d (%s %s): %s%s%s" % (base, n, st["slot"][0], st["slot"][1], st["result"] or "no END",
                       (" - " + st["reason"]) if st["reason"] else "", (" - paired rerun: " + st["paired"]) if st.get("paired") else ""))
    return out


def scored_problems(results, expect="auto", journal=None, frozen_ms=None):
    """Why the rings are NOT the section 7 matrix (empty list: eligible for a scored verdict).
    SPEC section 7: both builds; control 10, kill 20, hang 10, flood 10 per build (voided trials do
    not count); 60 s trials; matched plans and seeds across the builds.  Synthetic rings are never
    scored, and a ring without version 2 identity or a TRIAL event cannot be matched."""
    pr = []
    if expect != "auto":
        pr.append("--expect %s forces one fault on every ring: a matrix needs --expect auto (each ring's own observed fault)" % expect)
    builds = {}
    for r in results:
        builds.setdefault(r["build"], []).append(r)
    for b in SCORED_BUILDS:
        if b not in builds:
            pr.append("no %s build rings: the matrix needs both builds (%s)" % (b, " and ".join(SCORED_BUILDS)))
    if "unspecified" in builds:
        pr.append("a ring does not state its build (%s)" % _few([r["run_id"] for r in builds["unspecified"]]))
    shas = [r["sha256"] for r in results]
    if len(set(shas)) != len(shas):
        pr.append("duplicate ring (same bytes twice)")
    ids = [(r["build"], r["run_id"]) for r in results]
    if len(set(ids)) != len(ids):
        pr.append("duplicate run ID within a build")
    bad = {}
    for r in results:
        rid = "%s/%s" % (r["build"], r["run_id"])
        if r.get("synthetic"):
            bad.setdefault("synthetic rings are never scored", []).append(rid)
        if r.get("ring_version", 0) < 2:
            bad.setdefault("ring version 1 carries no identity or provenance", []).append(rid)
        if abs(r.get("duration_s", 0.0) - TRIAL_S) > TRIAL_TOL_S:
            bad.setdefault("trial is not 60 s (within %.1f s)" % TRIAL_TOL_S, []).append(rid)
        if r.get("trial") is None:
            bad.setdefault("no single TRIAL event: seed and plan are not recorded, so the trial cannot be matched", []).append(rid)
    for msg, rids in sorted(bad.items()):
        pr.append("%s: %s" % (msg, _few(rids)))
    pr.extend(journal if journal is not None else ["no journal: the total of trials is derived from the runner's journal (--journal), and a trial missing or run twice without a reason bars scoring"])
    # Q5 item 2: a scored row needs a VERIFIED manifest (its hash in the ring, equal to the file, and everything the ring recorded equal to
    # what the file said), a manifest that says scored, and no repeat flag.  Without one the row is UNSCORED, whatever else is true.
    nov, nsc, rep, nplan = [], [], [], []
    for r in results:
        rid = "%s/%s" % (r["build"], r["run_id"])
        if not r.get("manifest_verified"):
            nov.append(rid)
        elif (r["manifest"].get("scored") or "0") != "1":
            nsc.append(rid)
        elif r["manifest"].get("plan") != "builtin":
            nplan.append(rid)
        if r.get("repeat_flag"):
            rep.append(rid)
    if nov:
        pr.append("no verified manifest (the manifest file, its hash in the ring and what the ring recorded must agree): %s" % _few(nov))
    if nsc:
        pr.append("the manifest does not say scored=1: %s" % _few(nsc))
    if nplan:
        pr.append("the manifest's plan is not the built-in plan the schedule is defined on: %s" % _few(nplan))
    if rep:
        pr.append("the demo option --repeat was used (a repeating plan is never a scored run): %s" % _few(rep))
    counted = {}
    for r in results:
        if r["build"] in SCORED_BUILDS and not r.get("void"):
            counted.setdefault((r["build"], r["cell"]), []).append(r)
    # Q6 item 1: one period (the frozen one, from the manifest set), the target flag, the schedule's own offsets and phases, and the
    # measured flood exposure met in BOTH builds
    live = [r for rs_ in counted.values() for r in rs_]
    if frozen_ms is None:
        pr.append("no frozen period: the preregistration is not FROZEN (PREREG_STATUS and FROZEN_PERIOD_MS, set by the maintainer), so nothing is scored")
    else:
        off_p = sorted({round(r["period_ms"], 6) for r in live if abs(r["period_ms"] - frozen_ms) > 1e-6})
        if off_p:
            pr.append("rows at a period other than the frozen %d ms: %s ms" % (frozen_ms, ", ".join("%g" % p_ for p_ in off_p)))
        offm = sorted({str((r.get("manifest") or {}).get("period_ms")) for r in live if (r.get("manifest") or {}).get("period_ms") not in (str(frozen_ms), "%g" % frozen_ms)})
        if offm:
            pr.append("manifests at a period other than the frozen %d ms: %s" % (frozen_ms, ", ".join(offm)))
    periods = sorted({round(r["period_ms"], 6) for r in live})
    if len(periods) > 1:
        pr.append("the rows do not share one period: %s ms (one frozen period for the whole matrix)" % ", ".join("%g" % p_ for p_ in periods))
    mper = sorted({str((r.get("manifest") or {}).get("period_ms")) for r in live})
    if len(mper) > 1:
        pr.append("the manifests state more than one period: %s" % ", ".join(mper))
    noclock = [r["run_id"] for r in live if (r.get("clock") or {}).get("mode") != "on" or not (r.get("clock") or {}).get("bound") or (r.get("clock") or {}).get("verdict") != "ok"]
    if noclock:
        pr.append("rows without valid clock evidence (the guard files bound to the ring by run id and sha256, verdict ok; KC_CLOCK_GUARD=off is for unscored runs only): %s" % _few(noclock))
    notarget = [r["run_id"] for r in live if not r.get("target_ring")]
    if notarget:
        pr.append("rings without the target flag (not written by the QNX target): %s" % _few(notarget))
    if SCHEDULE is None:
        pr.append("tools/qnx/schedule.py could not be loaded: the schedule's offsets cannot be checked")
    else:
        off_bad, seed_bad = [], []
        for r in live:
            m_ = r.get("manifest") or {}
            try:
                sd = int(m_.get("seed"))
            except (TypeError, ValueError):
                seed_bad.append(r["run_id"])
                continue
            cell_ = r["cell"]
            if not SCHEDULE.seed_ok(cell_, sd):
                seed_bad.append(r["run_id"])
                continue
            if cell_ in ("kill", "hang", "flood"):
                try:
                    o_ = float(m_.get("offset_ms"))
                except (TypeError, ValueError):
                    o_ = None
                if o_ != SCHEDULE.offset_ms(cell_, sd) or m_.get("phase") != SCHEDULE.phase_of(cell_, sd):
                    off_bad.append(r["run_id"])
        if seed_bad:
            pr.append("seeds that are not the schedule's: %s" % _few(seed_bad))
        if off_bad:
            pr.append("phase or offset that is not the schedule's own for the seed: %s" % _few(off_bad))
    for r in live:
        if r["cell"] == "flood" and not r.get("flood_exposure_met"):
            pr.append("%s build flood trial %s did not meet the measured exposure (1,500 per second over 20 s)" % (r["build"], r["run_id"]))
    # the schedule in the spec (section 7), read from the manifests: kill = 5 per motion phase; hang = the phases in rotation (consecutive
    # seeds step through the plan's phases); every fault row names a phase and an offset
    PH = [w[0] for w in WAYPOINTS]
    for b in SCORED_BUILDS:
        def _mf(r_, k_):
            return (r_.get("manifest") or {}).get(k_)
        ks = counted.get((b, "kill"), [])
        if ks and all(_mf(r_, "phase") for r_ in ks):
            per = {p_: sum(1 for r_ in ks if _mf(r_, "phase") == p_) for p_ in PH}
            if any(n_ != 5 for n_ in per.values()) or len(ks) != 20:
                pr.append("%s build kill trials per phase are %s, the schedule is 5 each" % (b, ", ".join("%s %d" % kv for kv in per.items())))
        hs = counted.get((b, "hang"), [])
        if hs and all(_mf(r_, "phase") and str(_mf(r_, "seed")).isdigit() for r_ in hs):
            seq = [_mf(r_, "phase") for r_ in sorted(hs, key=lambda r_: int(_mf(r_, "seed")))]
            ok_rot = all(seq[i + 1] in PH and seq[i] in PH and PH.index(seq[i + 1]) == (PH.index(seq[i]) + 1) % len(PH) for i in range(len(seq) - 1))
            if not ok_rot:
                pr.append("%s build hang trials are not the phases in rotation: %s" % (b, ", ".join(seq)))
        for cell in ("kill", "hang", "flood"):
            bad_ = [r_["run_id"] for r_ in counted.get((b, cell), []) if r_.get("manifest") and (not _mf(r_, "phase") or not _mf(r_, "offset_ms"))]
            if bad_:
                pr.append("%s build %s trials without a phase or an offset in the manifest: %s" % (b, cell, _few(bad_)))
        fl = [r_["run_id"] for r_ in counted.get((b, "flood"), []) if not r_.get("flood_start_in_window", False)]
        if fl:
            pr.append("%s build flood trials that did not start between 2 s and 8 s: %s" % (b, _few(fl)))
    for b in SCORED_BUILDS:
        if b not in builds:
            continue
        for cell, need in REQUIRED.items():
            n = len(counted.get((b, cell), []))
            if n != need:
                pr.append("%s build: %d %s trials, the matrix needs %d (voided trials do not count)" % (b, n, cell, need))
    for cell in REQUIRED:
        keys = {}
        for b in SCORED_BUILDS:
            ks = [(r["trial"]["seed"], r["trial"]["plan"], (r.get("manifest") or {}).get("fault"), (r.get("manifest") or {}).get("phase"),
                   (r.get("manifest") or {}).get("offset_ms")) for r in counted.get((b, cell), []) if r.get("trial")]
            if len(set(ks)) != len(ks):
                pr.append("%s build, %s trials: the same (seed, plan) appears twice" % (b, cell))
            keys[b] = set(ks)
        if all(b in builds for b in SCORED_BUILDS) and keys["bounded"] != keys["shared"]:
            pr.append("%s trials are not matched across the builds: %d (seed, plan, fault, phase, offset) tuples only in the bounded build, %d only in the shared build"
                      % (cell, len(keys["bounded"] - keys["shared"]), len(keys["shared"] - keys["bounded"])))
    return pr


def aggregate(results, scored=False, expect="auto", journal=None, frozen_ms=None):
    """Matrix verdict.  With --scored the rings must BE the full matrix (scored_problems()); if not,
    the aggregate is UNSCORED (agg["scored"] False, the problems listed) and the exit status is
    non-zero.  Bounded: every counted trial must PASS and the kill restart median and max must meet
    their lines.  Shared: counted for completeness only; its failures and findings are published as
    observed (SPEC T9, T10) and do not fail the aggregate."""
    builds = {}
    for r in results:
        builds.setdefault(r["build"], []).append(r)
    agg = {"scored_requested": bool(scored), "scored": False, "builds": {}, "problems": []}
    if scored:
        agg["problems"] = scored_problems(results, expect, journal, frozen_ms)
        agg["scored"] = not agg["problems"]
    for b, rs in sorted(builds.items()):
        cells = {}
        for cell, need in REQUIRED.items():
            ts = [r for r in rs if r["cell"] == cell and not r.get("void")]
            vs = [r for r in rs if r["cell"] == cell and r.get("void")]
            cells[cell] = {"trials": len(ts), "required": need, "complete": len(ts) == need,
                           "passed": sum(1 for r in ts if r["result"] == "PASS"), "voided": len(vs),
                           "findings": sum(1 for r in ts if r.get("findings"))}
        entry = {"cells": cells}
        kills = [r for r in rs if r["cell"] == "kill" and not r.get("void")] if b == "bounded" else []
        if kills:
            rt = [r["fault_analysis"].get("restart_ms") for r in kills]
            got = [x for x in rt if x is not None]
            med = _median(got)
            stats = {"kill_trials": len(kills), "missing_recoveries": len(rt) - len(got),
                     "restart_median_ms": med, "restart_max_ms": max(got) if got else None,
                     "median_line_ms": LINE_RESTART_MEDIAN_MS, "max_line_ms": LINE_RESTART_MAX_MS}
            stats["pass"] = bool(got and not stats["missing_recoveries"] and med <= LINE_RESTART_MEDIAN_MS
                                 and max(got) <= LINE_RESTART_MAX_MS)
            entry["kill_restart"] = stats
        bpass = True
        if b == "bounded":
            for c in cells.values():
                if c["trials"] and c["passed"] != c["trials"]:
                    bpass = False
            if kills and not entry["kill_restart"]["pass"]:
                bpass = False
        entry["pass"] = bpass
        agg["builds"][b] = entry
    ok = all(e["pass"] for b, e in agg["builds"].items() if b == "bounded")
    if scored and not agg["scored"]:
        ok = False
    agg["pass"] = bool(ok)
    return agg


def main(argv=None):
    ap = argparse.ArgumentParser(description="Independent checker for Keeps Control rings")
    ap.add_argument("rings", nargs="+")
    ap.add_argument("--json", help="write the result JSON here (one run) or a list (several)")
    ap.add_argument("--expect", default="auto",
                    choices=["auto", "control", "kill", "hang", "flood", "freeze"])
    ap.add_argument("--manifest-dir", help="a directory of trial manifests, one RUN_ID.kcm per ring (several rings): each ring is verified against its own manifest; a ring without one is UNSCORED")
    ap.add_argument("--manifest", help="the trial manifest file (one ring): its sha256 must be the hash in the ring and the recorded injection must match it")
    ap.add_argument("--scored", action="store_true",
                    help="matrix verdict, only on the full SPEC section 7 matrix: both builds, 20 kill / 10 hang / "
                         "10 flood / 10 control trials each, 60 s, matched seeds and plans; anything less prints UNSCORED")
    ap.add_argument("--journal", help="the matrix runner's append-only journal (journal.tsv); with --scored the total of trials comes from it")
    ap.add_argument("--schedule-dir", help="the directory with schedule.tsv (default: the journal's directory)")
    ap.add_argument("--prereg", help="the preregistration file with PREREG_STATUS and FROZEN_PERIOD_MS (default: results/PREREGISTRATION.md)")
    ap.add_argument("--no-fail-exit", action="store_true", help="always exit 0 on a completed check")
    a = ap.parse_args(argv)
    frozen_ms = None
    if a.scored:                                           # Q7 item 2: a scored verdict needs the frozen period, and only at that period
        if SCHEDULE is None:
            print("check.py: tools/qnx/schedule.py could not be loaded; --scored refused", file=sys.stderr)
            return 2
        frozen_ms, why = SCHEDULE.prereg_frozen(a.prereg)
        if frozen_ms is None:
            print("check.py: --scored refused: %s" % why, file=sys.stderr)
            return 2
    results = []
    for p in a.rings:
        try:
            mpath = a.manifest if len(a.rings) == 1 else None
            if a.manifest_dir and mpath is None:
                cand = os.path.join(a.manifest_dir, load_ring(p)[0]["run_id"] + ".kcm")
                mpath = cand if os.path.isfile(cand) else None
            results.append(analyse(p, a.expect, mpath))
        except (OSError, ValueError, struct.error) as e:
            print("check.py: %s" % e, file=sys.stderr)
            return 2
    for r in results:
        print(summary(r))
        print()
    jp = None
    if a.journal:
        jp = journal_problems(a.journal, a.schedule_dir or os.path.dirname(os.path.abspath(a.journal)), results)
        for ln in journal_abandoned(a.journal):
            print(ln)
    agg = aggregate(results, a.scored, a.expect, jp, frozen_ms) if (len(results) > 1 or a.scored) else None
    if agg:
        for b, e in sorted(agg["builds"].items()):
            if "kill_restart" in e:
                print("kill aggregate (%s): %s" % (b, json.dumps(e["kill_restart"])))
        if agg["scored"]:
            label = "SCORED matrix"
        elif a.scored:
            label = "UNSCORED (--scored requested, but these rings are not the full matrix; no scored verdict)"
        else:
            label = "UNSCORED, exploratory: trial counts not enforced, pass --scored for the matrix verdict"
        for p_ in agg["problems"]:
            print("  not the matrix: " + p_)
        print("aggregate (%s): %s" % (label, json.dumps(agg, sort_keys=True)))
    if a.json:
        payload = results[0] if len(results) == 1 and not a.scored else {"runs": results, "aggregate": agg}
        with open(a.json, "w") as f:
            json.dump(payload, f, indent=1, sort_keys=True)
    if a.no_fail_exit:
        return 0
    if any(r["result"] == "FAIL" for r in results):
        return 1
    if agg and not agg["pass"]:
        return 1
    if any(r["result"] == "VOID" for r in results):
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
