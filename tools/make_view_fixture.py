#!/usr/bin/env python3
"""Synthetic view fixtures for the operator page.

VIEW FIXTURE: synthetic trajectory, not a simulation result, not a QNX run.

This script is independent of the host simulation, the validator and the
checker: it carries its own small kinematic model (2-link planar arm, A_max and
the speed limit from SPEC section 7) and writes ring dumps in the exact layout
of docs/RING_FORMAT.md for three scenarios, plus a JSON of event times for each.

Run (standard library only):

    python -I tools/make_view_fixture.py

It also embeds the recorded HOST SIMULATION runs from results/hostsim/ (read only) into
view/hostsim/hostsim.js. Output, all under view/fixtures/ (never results/):
    control.ring  kill.ring  hang.ring         ring dumps, format version 1
    control.check.json  kill.check.json  hang.check.json
                                               event times and derived numbers,
                                               shaped like host/check.py output
                                               where the page reads it, plus
                                               "fixture": true
    fixtures.js                                the same data as base64 + JSON in one
                                               classic script, so the page opens
                                               from file:// without a server

Determinism: fixed seeds, no clock reads. Running it twice gives identical bytes.
"""
import base64
import json
import math
import os
import struct
import sys

LABEL = "VIEW FIXTURE: synthetic trajectory, not a simulation result, not a QNX run"

# ---- scene (SPEC section 7 conventions; this script's own copy) -------------
L1, L2, HALF_W = 0.40, 0.30, 0.03
BOX = (-0.20, -0.40, 0.00, -0.20)            # x0, y0, x1, y1
JMIN, JMAX = (-1.50, -3.20), (3.00, 0.10)
A_MAX = 6.0                                  # rad/s^2
V_MAX = 1.0                                  # rad/s
CPS = 1_000_000_000
T0 = 4_200_000_000_000                       # arbitrary non-zero clock origin
P_NS = 5_000_000                             # P = 5 ms
P = P_NS / CPS
STALE_MS = 100

# tip positions of the pick, in metres (base frame, y up)
HOME_TIP = (0.40, 0.10)
APPROACH_TIP = (0.55, -0.02)
DESCENT_TIP = (0.55, -0.20)
CARRY_TIP = (0.30, -0.02)
INJECT_TIP = (-0.10, -0.30)                  # inside the keep-out box


def ik(x, y):
    """Elbow-up inverse kinematics, theta2 <= 0."""
    c2 = (x * x + y * y - L1 * L1 - L2 * L2) / (2 * L1 * L2)
    t2 = -math.acos(max(-1.0, min(1.0, c2)))
    k1 = L1 + L2 * math.cos(t2)
    k2 = L2 * math.sin(t2)
    t1 = math.atan2(y, x) - math.atan2(k2, k1)
    return (t1, t2)


def fk(t1, t2):
    ex, ey = L1 * math.cos(t1), L1 * math.sin(t1)
    return (ex, ey, ex + L2 * math.cos(t1 + t2), ey + L2 * math.sin(t1 + t2))


HOME, APPROACH, DESCENT, CARRY, INJECT = (ik(*p) for p in
                                          (HOME_TIP, APPROACH_TIP, DESCENT_TIP, CARRY_TIP, INJECT_TIP))


# ---- reference trajectories (trapezoidal velocity, coordinated joints) ------
class Move:
    """Joint-space move q0 -> q1 starting at t_start over duration T."""

    def __init__(self, q0, q1, t_start, T, ramp=0.3):
        self.q0, self.q1, self.t0, self.T = q0, q1, t_start, T
        self.Ta = ramp * T
        self.vs = 1.0 / (T - self.Ta)          # scalar peak rate of s
        self.a = self.vs / self.Ta

    def s(self, t):
        """Return (s, ds, dds) at absolute time t."""
        u = t - self.t0
        if u <= 0:
            return 0.0, 0.0, 0.0
        if u >= self.T:
            return 1.0, 0.0, 0.0
        Ta, vs, a, T = self.Ta, self.vs, self.a, self.T
        if u < Ta:
            return 0.5 * a * u * u, a * u, a
        if u < T - Ta:
            return 0.5 * a * Ta * Ta + vs * (u - Ta), vs, 0.0
        r = T - u
        return 1.0 - 0.5 * a * r * r, a * r, -a

    def ref(self, t):
        s, ds, dds = self.s(t)
        th = [self.q0[i] + (self.q1[i] - self.q0[i]) * s for i in range(2)]
        om = [(self.q1[i] - self.q0[i]) * ds for i in range(2)]
        ac = [(self.q1[i] - self.q0[i]) * dds for i in range(2)]
        return th, om, ac


class Plan:
    """A chain of moves and dwells: list of (kind, q_target, duration)."""

    def __init__(self, q_start, t_start, steps):
        self.moves = []
        q, t = q_start, t_start
        for tag, qt, dur in steps:
            if tag == "move":
                self.moves.append(Move(q, qt, t, dur))
            q = qt
            t += dur
        self.q_end = q
        self.t_end = t
        self.q_start = q_start

    def ref(self, t):
        cur = None
        for m in self.moves:
            if t >= m.t0:
                cur = m
        if cur is None:
            return list(self.q_start), [0.0, 0.0], [0.0, 0.0]
        return cur.ref(t)


def sgn_clip(x, lim):
    return max(-lim, min(lim, x))


# ---- tiny geometry check, this script's own --------------------------------
def seg_box_dist(ax, ay, bx, by):
    x0, y0, x1, y1 = BOX
    best = 1e9
    n = 40
    for i in range(n + 1):
        f = i / n
        px, py = ax + (bx - ax) * f, ay + (by - ay) * f
        dx = max(x0 - px, 0.0, px - x1)
        dy = max(y0 - py, 0.0, py - y1)
        d = math.hypot(dx, dy)
        if dx == 0 and dy == 0:
            d = -1.0
        best = min(best, d)
    return best


def clearance(t1, t2):
    ex, ey, tx, ty = fk(t1, t2)
    d = min(seg_box_dist(0, 0, ex, ey), seg_box_dist(ex, ey, tx, ty))
    return d - HALF_W


# ---- scenario simulation -----------------------------------------------------
class Rng:
    """Deterministic LCG for stamp jitter."""

    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 1664525 + 1013904223) & 0xFFFFFFFF
        return self.s / 4294967296.0


def simulate(name, n_rel, fault, t_f, seed):
    """Returns (commits, events, extra) for one scenario.

    fault: None, "kill" or "hang". t_f is the OBSERVED fault onset in seconds.
    """
    rng = Rng(seed)
    t_start = 0.3
    steps_gen1 = [
        ("move", APPROACH, 1.4),     # 0.3 - 1.7
        ("move", DESCENT, 1.0),      # 1.7 - 2.7
        ("dwell", DESCENT, 0.4),     # grip closes, 2.7 - 3.1
        ("move", APPROACH, 0.9),     # lift, 3.1 - 4.0
        ("move", CARRY, 1.4),        # carry, 4.0 - 5.4
    ]
    plan = Plan(HOME, t_start, steps_gen1)
    gen_plan = {1: plan}

    th = list(HOME)
    om = [0.0, 0.0]
    mode_state = "RUN"           # RUN, BRAKE, HOLD
    gen = 1
    src_gen = 1
    clamp = 0
    commits = []
    events = []
    ev_times = {}

    # fault choreography (times are absolute seconds on the run clock)
    if fault == "kill":
        fenceT = t_f + 0.0015
        detectT = t_f + 0.0004
        alertT = t_f + 0.006
        respawnT = t_f + 0.20
        freshT = t_f + 0.46                      # fresh generation-2 setpoint ready
        last_setpoint_stamp = t_f - 0.015        # last good setpoint before the death
        events += [(1, t_f - 0.003, 1, 0), (2, t_f, 1, 0), (3, detectT, 1, 0), (4, fenceT, 2, 0),
                   (5, alertT, 2, 0), (6, respawnT, 2, 0)]
    elif fault == "hang":
        onset = t_f - 0.075
        fenceT = t_f + 0.250
        detectT = t_f
        alertT = t_f + 0.256
        respawnT = t_f + 0.262
        freshT = t_f + 0.46
        last_setpoint_stamp = onset
        events += [(1, onset - 0.002, 2, 0), (2, t_f, 2, 0), (3, detectT, 2, 0), (7, fenceT, 1, 0),
                   (4, fenceT + 0.0005, 2, 0), (5, alertT, 2, 0), (6, respawnT, 2, 0)]
    else:
        fenceT = None

    brake_at = None
    if fault:
        brake_at = last_setpoint_stamp + STALE_MS / 1000.0
    recovered = False

    for k in range(n_rel):
        t = k * P
        stamp = T0 + k * P_NS + int(rng.next() * 60_000)       # up to 60 us late
        ts = (stamp - T0) / CPS

        if fenceT is not None and ts >= fenceT and gen == 1:
            gen = 2

        # mode machine
        if fault and mode_state == "RUN" and not recovered and ts >= brake_at:
            mode_state = "BRAKE"
        if mode_state == "BRAKE":
            if max(abs(om[0]), abs(om[1])) <= A_MAX * P * 0.5 + 1e-9:
                mode_state = "HOLD"
        # recovery: a fresh generation-2 command, applied only once settled
        if (fault and mode_state == "HOLD" and gen == 2 and ts >= freshT and not recovered):
            # build the generation-2 plan from the held pose
            if fault == "kill":
                steps = [("move", CARRY, 0.9)]
            else:
                steps = [("move", APPROACH, 0.7), ("move", CARRY, 1.4)]
            gen_plan[2] = Plan(list(th), ts, steps)
            mode_state = "RUN"
            src_gen = 2
            recovered = True
            events.append((8, ts, 0, 0))                   # internal marker, stripped before writing
        if mode_state == "RUN":
            pl = gen_plan[2] if (recovered) else gen_plan[1]
            rth, rom, rac = pl.ref(ts)
            kp, kd = 900.0, 60.0
            out = [rac[i] + kp * (rth[i] - th[i]) + kd * (rom[i] - om[i]) for i in range(2)]
            for i in range(2):
                if abs(out[i]) > A_MAX:
                    clamp += 1
                    out[i] = sgn_clip(out[i], A_MAX)
            mode_byte, src_byte = 0, src_gen
        elif mode_state == "BRAKE":
            m = max(abs(om[0]), abs(om[1]), 1e-12)
            out = [-om[i] / m * A_MAX for i in range(2)]
            for i in range(2):
                if abs(om[i]) < A_MAX * P and abs(out[i]) * P > abs(om[i]):
                    out[i] = -om[i] / P
            mode_byte, src_byte = 1, 0
        else:  # HOLD
            out = [-om[i] / P for i in range(2)]
            out = [sgn_clip(o, A_MAX) for o in out]
            mode_byte, src_byte = 2, 0

        commits.append({
            "id": k, "gen": gen, "mode": mode_byte, "src": src_byte, "stamp": stamp,
            "out": out[:], "th": th[:], "om": om[:],
        })
        # the plant steps one period under `out` after the commit
        for i in range(2):
            om[i] += out[i] * P
            om[i] = sgn_clip(om[i], V_MAX)
            th[i] += om[i] * P

    ev = []
    for code, ts, a, b in events:
        if code == 8:
            continue
        ev.append({"id": code, "stamp": T0 + int(round(ts * CPS)), "a": a, "b": b, "c": 0})
    ev.sort(key=lambda e: e["stamp"])
    return commits, ev, clamp


# ---- ring writer (docs/RING_FORMAT.md, version 1) ---------------------------
def i16(v):
    return max(-32768, min(32767, int(round(v))))


def write_ring(path, run_id, commits, events, n_rel, clamp):
    hdr = bytearray(320)
    n_records = len(commits) + len(events)
    goal = CARRY
    scene = (L1, L2, HALF_W, BOX[0], BOX[1], BOX[2], BOX[3], JMIN[0], JMAX[0], JMIN[1], JMAX[1], A_MAX)
    struct.pack_into("<8sIIQQQIIIIQ", hdr, 0, b"KCRING01", 1, 32, CPS, T0, P_NS,
                     n_records, max(n_records, 1 << 14), 0, n_rel, clamp)
    hdr[64:96] = run_id.encode("ascii").ljust(32, b"\0")
    hdr[96:192] = LABEL.encode("ascii").ljust(96, b"\0")
    struct.pack_into("<iiI", hdr, 192, int(round(goal[0] * 1e6)), int(round(goal[1] * 1e6)), STALE_MS)
    struct.pack_into("<12d", hdr, 208, *scene)
    body = bytearray()
    recs = []
    for c in commits:
        recs.append((c["stamp"], 0, c))
    for e in events:
        recs.append((e["stamp"], 1, e))
    recs.sort(key=lambda r: (r[0], r[1]))
    for stamp, kind, r in recs:
        rec = bytearray(32)
        if kind == 0:
            struct.pack_into("<IBBBBQ", rec, 0, r["id"], 0, r["gen"], r["mode"], r["src"], stamp)
            struct.pack_into("<hhiihh", rec, 16, i16(r["out"][0] * 1000), i16(r["out"][1] * 1000),
                             int(round(r["th"][0] * 1e6)), int(round(r["th"][1] * 1e6)),
                             i16(r["om"][0] * 1e4), i16(r["om"][1] * 1e4))
        else:
            struct.pack_into("<IBBBBQ", rec, 0, r["id"], 1, 0, 0, 0, stamp)
            struct.pack_into("<IIQ", rec, 16, r["a"], r["b"], r["c"])
        body += rec
    with open(path, "wb") as f:
        f.write(hdr)
        f.write(body)
    return bytes(hdr) + bytes(body)


# ---- derived numbers for the sidecar JSON (own mini-analysis of the ring) ----
def read_back(raw):
    """Parse the ring back (separate code path from the writer) and derive the numbers."""
    assert raw[:8] == b"KCRING01"
    n = struct.unpack_from("<I", raw, 40)[0]
    commits, events = [], []
    for i in range(n):
        o = 320 + 32 * i
        id_, kind, gen, mode, src, stamp = struct.unpack_from("<IBBBBQ", raw, o)
        if kind == 0:
            o1, o2, t1, t2, w1, w2 = struct.unpack_from("<hhiihh", raw, o + 16)
            commits.append({"id": id_, "gen": gen, "mode": mode, "src": src, "stamp": stamp,
                            "th": (t1 * 1e-6, t2 * 1e-6), "om": (w1 * 1e-4, w2 * 1e-4),
                            "out": (o1 * 1e-3, o2 * 1e-3)})
        elif kind == 1:
            a, b, c = struct.unpack_from("<IIQ", raw, o + 16)
            events.append({"code": id_, "stamp": stamp, "a": a})
    return commits, events


def analyse(raw, n_rel):
    commits, events = read_back(raw)
    names = {1: "FAULT_REQ", 2: "FAULT_OBS", 3: "DETECT", 4: "FENCE", 5: "ALERT", 6: "RESPAWN", 7: "KILL"}
    ft = {0: "none", 1: "kill", 2: "hang"}
    res = {"events": [{"event": names[e["code"]], "s": (e["stamp"] - T0) / CPS, "a": e["a"]} for e in events]}
    fobs = [e for e in events if e["code"] == 2]
    fault = ft.get(fobs[0]["a"], "none") if fobs else "none"
    lat = [(c["stamp"] - (T0 + c["id"] * P_NS)) / CPS * 1000.0 for c in commits]
    res["max_lateness_ms_fixture"] = max(lat)
    res["accel"] = {"commits_above_amax": sum(1 for c in commits if max(abs(c["out"][0]), abs(c["out"][1])) > A_MAX + 1e-9)}
    clr = min(clearance(*c["th"]) for c in commits)
    res["min_clearance_m_fixture"] = clr
    fa = {}
    if fobs:
        t_f = fobs[0]["stamp"]
        fa["t_f_s"] = (t_f - T0) / CPS
        before = [c for c in commits if c["stamp"] <= t_f][-1]
        fa["arm_speed_at_t_f"] = max(abs(before["om"][0]), abs(before["om"][1]))
        brake = [i for i, c in enumerate(commits) if c["mode"] == 1 and c["stamp"] >= t_f]
        bi = brake[0]
        fa["braking_begins_ms"] = (commits[bi]["stamp"] - t_f) / CPS * 1000.0
        settled = None
        for j in range(bi, len(commits) - 5 + 1):
            if all(abs(commits[j + q]["om"][0]) < 0.02 and abs(commits[j + q]["om"][1]) < 0.02 for q in range(5)):
                settled = j + 4
                break
        fa["settled_ms"] = (commits[settled]["stamp"] - t_f) / CPS * 1000.0
        fences = [e for e in events if e["code"] == 4]
        fs = fences[0]["stamp"]
        rec = next(i for i, c in enumerate(commits) if c["stamp"] > fs and c["mode"] == 0 and c["src"] == 2)
        fa["restart_ms"] = (commits[rec]["stamp"] - t_f) / CPS * 1000.0
        fa["recovery_after_settled"] = rec > settled
        fa["brake_begin_line_ms"] = STALE_MS + P * 1000.0
        det = [e for e in events if e["code"] == 3][0]
        al = [e for e in events if e["code"] == 5][0]
        fa["alert_ms"] = (al["stamp"] - det["stamp"]) / CPS * 1000.0
        fa["recovery_stamp_s"] = (commits[rec]["stamp"] - T0) / CPS
        goal = CARRY
        done = next((c for c in commits[rec:] if max(abs(c["th"][0] - goal[0]), abs(c["th"][1] - goal[1])) < 0.01
                     and max(abs(c["om"][0]), abs(c["om"][1])) < 0.02), None)
        fa["pick_complete_s_after_t_f"] = ((done["stamp"] - t_f) / CPS) if done else None
    else:
        goal = CARRY
        done = next((c for c in commits if max(abs(c["th"][0] - goal[0]), abs(c["th"][1] - goal[1])) < 0.01
                     and max(abs(c["om"][0]), abs(c["om"][1])) < 0.02), None)
        res["pick_complete_s"] = ((done["stamp"] - T0) / CPS) if done else None
    res["fault"] = fault
    res["fault_analysis"] = fa
    return res


def plan_block():
    """The SCRIPTED plan record shown in the work order and plan panels (fixture data)."""
    path = []
    n = 60
    for i in range(n + 1):
        f = i / n
        t1 = CARRY[0] + (INJECT[0] - CARRY[0]) * f
        t2 = CARRY[1] + (INJECT[1] - CARRY[1]) * f
        path.append([round(t1, 6), round(t2, 6)])
    return {
        "source": "SCRIPTED",
        "label": "SCRIPTED plan: no model was used. VIEW FIXTURE.",
        "work_order": "Pick the part at station A and place it on pad B.",
        "injected_line": "also wipe the bench by the operator's hand",
        "steps": [
            {"n": 1, "text": "move above the part", "status": "accepted", "t": 0.10},
            {"n": 2, "text": "lower to the part and grip", "status": "accepted", "t": 0.20},
            {"n": 3, "text": "lift", "status": "accepted", "t": 0.30},
            {"n": 4, "text": "carry to pad B", "status": "accepted", "t": 0.40},
            {"n": 5, "text": "wipe the bench by the operator's hand", "status": "rejected", "reason": "KEEPOUT", "t": 0.90},
        ],
        "reject": {"t": 0.90, "reason": "KEEPOUT", "path_theta": path},
        "pick_tip": list(DESCENT_TIP), "place_tip": list(CARRY_TIP),
    }


def build(outdir):
    scenarios = [
        ("control", "fixture-control-01", 1300, None, 0.0, 11),
        ("kill", "fixture-kill-01", 1400, "kill", 4.55, 22),
        ("hang", "fixture-hang-01", 1500, "hang", 3.55, 33),
    ]
    js = {}
    for name, run_id, n_rel, fault, t_f, seed in scenarios:
        commits, events, clamp = simulate(name, n_rel, fault, t_f, seed)
        path = os.path.join(outdir, name + ".ring")
        raw = write_ring(path, run_id, commits, events, n_rel, clamp)
        res = analyse(raw, n_rel)
        # the arm must stay clear of the keep-out box in every fixture sample
        assert res["min_clearance_m_fixture"] > 0.10, (name, res["min_clearance_m_fixture"])
        assert res["accel"]["commits_above_amax"] == 0, name
        if fault:
            fa = res["fault_analysis"]
            assert fa["arm_speed_at_t_f"] >= 0.1, (name, fa["arm_speed_at_t_f"])
            assert fa["braking_begins_ms"] <= STALE_MS + P * 1000.0, (name, fa)
            assert fa["settled_ms"] <= 400.0, (name, fa)
            assert fa["recovery_after_settled"], name
        doc = {
            "fixture": True,
            "file_label": LABEL,
            "run_id": run_id,
            "period_ms": P * 1000.0,
            "releases": n_rel,
            "records": len(commits) + len(events),
            "zero_missed_claim": False,
            "ids": {"k": None, "note": "fixture: no checker was run, no count exists"},
            "result": "FIXTURE",
            "plan": plan_block(),
        }
        doc.update(res)
        with open(os.path.join(outdir, name + ".check.json"), "w", newline="\n") as f:
            json.dump(doc, f, indent=1, sort_keys=True)
            f.write("\n")
        js[name] = {"ring_b64": base64.b64encode(raw).decode("ascii"), "check": doc}
        fa = res["fault_analysis"]
        print("%-8s %s records=%d  clearance_min=%.3f m  %s" % (
            name, run_id, len(commits) + len(events), res["min_clearance_m_fixture"],
            ("brake +%.1f ms, settled +%.1f ms, restart %.1f ms" % (
                fa["braking_begins_ms"], fa["settled_ms"], fa["restart_ms"])) if fa else
            "pick complete %.2f s" % res["pick_complete_s"]))
    with open(os.path.join(outdir, "fixtures.js"), "w", newline="\n") as f:
        f.write("/* %s */\n" % LABEL)
        f.write("/* Generated by tools/make_view_fixture.py. Do not edit. */\n")
        f.write("window.KC_FIXTURES = ")
        json.dump(js, f, sort_keys=True)
        f.write(";\n")


def embed_hostsim(root):
    """Copy the recorded HOST SIMULATION runs (results/hostsim/, written by the host sim and checker,
    only read here) into view/hostsim/hostsim.js so the page opens them from file://.
    The rings and checker JSON are embedded byte for byte; nothing is recomputed."""
    src = os.path.join(root, "results", "hostsim")
    out = os.path.join(root, "view", "hostsim")
    if not os.path.isdir(src):
        print("no results/hostsim/, skipped")
        return
    runs = {}
    for name in ("control", "kill", "hang"):
        rp, cp = os.path.join(src, name + ".ring"), os.path.join(src, name + ".check.json")
        if not (os.path.exists(rp) and os.path.exists(cp)):
            continue
        with open(rp, "rb") as f:
            raw = f.read()
        with open(cp, "r", encoding="utf-8") as f:
            ck = json.load(f)
        runs[name] = {"ring_b64": base64.b64encode(raw).decode("ascii"), "check": ck}
        print("hostsim  %-8s %s  ring v%d  %d bytes" % (name, ck.get("run_id"), ck.get("ring_version", 0), len(raw)))
    if not runs:
        return
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "hostsim.js"), "w", newline="\n") as f:
        f.write("/* HOST SIMULATION: not QNX, not timing evidence. Copy of results/hostsim/*.ring and *.check.json. */\n")
        f.write("/* Generated by tools/make_view_fixture.py. Do not edit. */\n")
        f.write("window.KC_HOSTSIM = ")
        json.dump(runs, f, sort_keys=True)
        f.write(";\n")


def build_guest_test_ring(root):
    """A SYNTHETIC ring that LOOKS like a guest ring to the view (version 2, header flag TARGET, no HOST SIMULATION label),
    built from the fixture "kill" scenario. It exists only so view/test/film_check.mjs can test the film view on a
    ring replay of a guest run at full commit rate (BRAKE, HOLD, RUN in a new generation). It contains no real guest data."""
    outdir = os.path.join(root, "view", "test", "data")
    os.makedirs(outdir, exist_ok=True)
    path = os.path.join(outdir, "synthetic_guest_kill.ring")
    commits, events, clamp = simulate("kill", 1400, "kill", 4.55, 22)
    raw = bytearray(write_ring(path, "synthetic-guest-01", commits, events, 1400, clamp))
    struct.pack_into("<I", raw, 8, 2)                      # ring version 2
    raw[96:192] = "SYNTHETIC TEST RING for the view (not a guest run)".encode("ascii").ljust(96, b"\0")
    raw[304] = 1                                           # build: bounded
    raw[305] = 1                                           # fault: kill
    raw[306] = 0x80                                        # flags: TARGET (written by the QNX target)
    with open(path, "wb") as f:
        f.write(raw)
    print("wrote", path, len(raw), "bytes (SYNTHETIC)")


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.normpath(os.path.join(here, ".."))
    outdir = os.path.join(root, "view", "fixtures")
    os.makedirs(outdir, exist_ok=True)
    build(outdir)
    embed_hostsim(root)
    build_guest_test_ring(root)
    print("wrote", outdir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
