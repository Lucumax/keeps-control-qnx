"""Synthetic evidence-ring writer for the checker tests.  Standard library only.

It writes rings in the docs/RING_FORMAT.md layout WITHOUT running any binary
built from target/ or host/, so the checker can be tested on any host (this is
what keeps the checker tests runnable when the host simulation executable
cannot start).  The data is SYNTHETIC: a one-joint kinematic story
(joint 1 moves, joint 2 fixed) with exact integer bookkeeping.  It is not a
simulation result and not a QNX run; the header label says so.

It carries its own copy of the scene numbers (never reads target/ or host/).
Records are kept as dicts until write(), so a test can edit them before
writing.  version=1 writes the old layout (no SRC records, no identity
fields) for reproducing defects against the pre-fix checker.
"""
import hashlib
import os
import struct

HDR, REC = 320, 32
CPS = 10 ** 9
T0 = CPS
P = 5_000_000                       # 5 ms in cycles
MS = 1_000_000
S_MS = 100
LAT = 50_000                        # commit stamp = release + 50 us
SCENE = (0.40, 0.30, 0.03, -0.20, -0.40, 0.00, -0.20, -1.5, 3.0, -3.2, 0.1, 6.0)
TH2 = -1.2                          # joint 2 stays here
LABEL = "SYNTHETIC RING FOR CHECKER TESTS: not a simulation, not QNX, not timing evidence"
DT = P / CPS

EV_FAULT_REQ, EV_FAULT_OBS, EV_DETECT, EV_FENCE, EV_ALERT, EV_RESPAWN, EV_KILL, EV_TRIAL = 1, 2, 3, 4, 5, 6, 7, 8
EV_CEILING, EV_MANIFEST0, EV_MANIFEST1 = 9, 10, 11
EV_DOOR_STATS, EV_PHASE_OBS = 12, 13
EV_FAULT_DISPATCH = 17
EV_CLEANUP, EV_INVALID_APPLIED, EV_DOOR_CLASS = 14, 15, 16
WAYPOINTS = [("approach", (524200, -1348600), 1.6), ("descent", (143900, -1175100), 1.6), ("lift", (524200, -1348600), 1.2), ("carry", (774300, -2298300), 2.0)]
PLAN_START_S = 0.5
FLAG_MANIFEST = 0x40
FLAG_REPEAT = 0x20
FLAG_TARGET = 0x80
SAMPLE_LAT = 20_000                 # the plant state is sampled 20 us after the release
FT_NONE, FT_KILL, FT_HANG, FT_FLOOD, FT_FREEZE = 0, 1, 2, 3, 4
M_RUN, M_BRAKE, M_HOLD = 0, 1, 2
BUILD_BOUNDED, BUILD_SHARED = 1, 2


def release(k):
    return T0 + k * P


class Ring:
    def __init__(self, run_id="GEN", version=2, build=BUILD_BOUNDED, fault=FT_NONE, total=1000,
                 goal=(0.0, TH2), label=LABEL, flood=(0, 0, 0), dropped=0, scene=SCENE, capacity=None, flags=0, samples=False):
        self.run_id, self.version, self.build, self.fault = run_id, version, build, fault
        self.total, self.goal, self.label = total, goal, label
        self.flood, self.dropped, self.scene = flood, dropped, scene
        self.capacity = capacity
        self.flags, self.samples = flags, samples       # flags: header byte 306; samples: write a SAMPLE record before each commit
        self.recs = []

    # -- records (dicts, in write order)
    def commit(self, k, mode, src, acc, th, om, gen=1, stamp=None):
        self.recs.append({"kind": 0, "id": k, "gen": gen, "mode": mode, "src": src,
                          "stamp": release(k) + LAT if stamp is None else stamp,
                          "out": round(acc * 1e3), "th": (round(th[0] * 1e6), round(th[1] * 1e6)),
                          "om": (round(om[0] * 1e4), round(om[1] * 1e4))})

    def sample(self, k, stamp, gen=1):
        self.recs.append({"kind": 4, "id": k, "gen": gen, "stamp": stamp})

    def srcrec(self, seq, gen, accept, apply_id):
        if self.version >= 2:
            self.recs.append({"kind": 3, "id": seq, "gen": gen, "stamp": accept, "apply": apply_id})

    def event(self, code, stamp, a=0, b=0, c=0):
        self.recs.append({"kind": 1, "id": code, "stamp": stamp, "a": a, "b": b, "c": c})

    def missed(self, k, stamp, gen=1):
        self.recs.append({"kind": 2, "id": k, "gen": gen, "stamp": stamp})

    # -- selectors for tests
    def commits(self):
        return [r for r in self.recs if r["kind"] == 0]

    def events(self, code):
        return [r for r in self.recs if r["kind"] == 1 and r["id"] == code]

    def srcs(self):
        return [r for r in self.recs if r["kind"] == 3]

    # -- serialisation
    def pack(self):
        h = bytearray(HDR)
        h[0:8] = b"KCRING01"
        struct.pack_into("<II", h, 8, self.version, REC)
        struct.pack_into("<QQQ", h, 16, CPS, T0, P)
        n = len(self.recs)
        struct.pack_into("<IIII", h, 40, n, self.capacity or (n + 64), self.dropped, self.total)
        struct.pack_into("<Q", h, 56, 0)
        h[64:64 + len(self.run_id)] = self.run_id.encode("ascii")
        h[96:96 + len(self.label)] = self.label.encode("ascii")
        struct.pack_into("<ii", h, 192, round(self.goal[0] * 1e6), round(self.goal[1] * 1e6))
        struct.pack_into("<I", h, 200, S_MS)
        struct.pack_into("<12d", h, 208, *self.scene)
        if self.version >= 2:
            h[304] = self.build
            h[305] = self.fault
            h[306] = self.flags
            struct.pack_into("<III", h, 308, *self.flood)
        out = bytearray(h)
        for r in self.recs:
            b = bytearray(REC)
            struct.pack_into("<I", b, 0, r["id"])
            b[4] = r["kind"]
            struct.pack_into("<Q", b, 8, r["stamp"])
            if r["kind"] == 0:
                b[5], b[6], b[7] = r["gen"], r["mode"], r["src"]
                struct.pack_into("<hhiihh", b, 16, r["out"], 0, r["th"][0], r["th"][1], r["om"][0], r["om"][1])
            elif r["kind"] == 1:
                struct.pack_into("<IIQ", b, 16, r["a"], r["b"], r["c"])
            elif r["kind"] in (2, 4):
                b[5] = r["gen"]
            elif r["kind"] == 3:
                b[5] = r["gen"]
                struct.pack_into("<I", b, 16, r["apply"])
            out += b
        return bytes(out)

    def write(self, path):
        with open(path, "wb") as f:
            f.write(self.pack())
        return path


# ---------------------------------------------------------------- scenarios
class _Joint:
    """Joint 1 with the plant's bookkeeping: the commit records the state the
    output was computed from, then the state advances one period under it."""

    def __init__(self, ring, th0=0.7):
        self.r, self.th, self.om = ring, th0, 0.0
        self.k = 0
        self.seq = {}                      # generation -> last sequence number
        self.last_accept = None

    def step(self, mode, src, acc, gen=1):
        if self.r.samples:
            self.r.sample(self.k, release(self.k) + SAMPLE_LAT, gen)
        self.r.commit(self.k, mode, src, acc, (self.th, TH2), (self.om, 0.0), gen=gen)
        self.th += self.om * DT + 0.5 * acc * DT * DT
        self.om += acc * DT
        self.k += 1

    def newsrc(self, gen, accept):
        self.seq[gen] = self.seq.get(gen, 0) + 1
        self.last_accept = accept
        self.r.srcrec(self.seq[gen], gen, accept, self.k)

    def move(self, steps, acc, gen, src, last_accept_offset_ms=1.0, refresh=5):
        """RUN for `steps` releases at constant acc.  A fresh source record
        (a command accepted 1 ms before its release) every `refresh` releases."""
        for i in range(steps):
            if i % refresh == 0:
                self.newsrc(gen, release(self.k) - int(last_accept_offset_ms * MS))
            self.step(M_RUN, src, acc, gen)

    def hold(self, steps, gen=1):
        for _ in range(steps):
            self.step(M_HOLD, 0, 0.0, gen)

    def brake(self, A=5.0, gen=1):
        """Coordinated brake to rest, then BRAKE until 5 settled commits, then
        the first HOLD commit (the plant's own mode logic)."""
        cnt = 0
        while True:
            if abs(self.om) < 0.02:
                cnt += 1
            else:
                cnt = 0
            if cnt >= 5:
                break
            if abs(self.om) <= A * DT:
                acc = -self.om / DT
            else:
                acc = -A if self.om > 0 else A
            self.step(M_BRAKE, 0, acc, gen)
        self.step(M_HOLD, 0, 0.0, gen)


def _pick(j, gen, src, v=0.3, cruise=100, a=3.0):
    n = int(round(v / (a * DT)))
    j.move(n, a, gen, src)
    j.move(cruise, 0.0, gen, src)
    j.move(n, -a, gen, src)


def _make_run(kind="control", run_id="GEN", build=BUILD_BOUNDED, version=2, total=1500, k_f=200,
             accept2_ms=150.0, apply_delay_ms=3.0, omit_respawn=False, omit_fence=False,
             hb_timeout_ms=250.0, flood=(0, 0, 0), v_peak=0.5, seed=None, plan=1, label=LABEL, target=False, fence_at_detect=False):
    """kind: control | kill | hang | flood.  Returns a Ring.
    kill: planner (gen 1) dies at t_f, supervisor fences (gen 2) and respawns;
          the gen-2 command is accepted accept2_ms after the fence+respawn and
          applied apply_delay_ms later (after the arm has settled).
    hang: the planner stops commanding; t_f is the first missed heartbeat;
          the supervisor kills and fences hb_timeout_ms later (bounded build),
          or nothing happens (shared build: set build=BUILD_SHARED)."""
    fault = {"control": FT_NONE, "kill": FT_KILL, "hang": FT_HANG, "flood": FT_FLOOD}[kind]
    if kind == "flood":
        # the claimed exposure window must lie inside the trial (R2 finding 8): onset at release 500 (2.5 s after t0: the spec starts a flood between 2 s and 8 s)
        total = max(total, 500 + flood[2] // 5 + 200)
    r = Ring(run_id=run_id, version=version, build=build, fault=fault, total=total, flood=flood, label=label,
             flags=FLAG_TARGET if target else 0, samples=target)
    if seed is not None and version >= 2:
        r.event(EV_TRIAL, T0, seed, 0, plan)               # which seed and plan this trial ran
    if target and build == BUILD_BOUNDED:
        r.event(EV_CEILING, T0 - MS, 1, 1, 0)              # the supervisor's probe of generation 1 passed
    j = _Joint(r)
    j.hold(100)
    # approach: accelerate to 0.5 rad/s and cruise
    if kind in ("control", "flood"):
        n0 = int(round(v_peak / (4.0 * DT)))
        j.move(n0, 4.0, 1, 1)
        j.move(150, 0.0, 1, 1)
        j.move(n0, -4.0, 1, 1)
        j.hold(total - j.k)
        r.goal = (j.th, TH2)
        if kind == "flood":
            t_f = release(500) + 2_900_000
            r.event(EV_FAULT_REQ, t_f, FT_FLOOD)
            r.event(EV_FAULT_OBS, t_f, FT_FLOOD)
        return r
    # kill / hang: cruise until k_f at 0.5 rad/s
    j.move(25, 4.0, 1, 1)
    j.move(k_f - j.k, 0.0, 1, 1)
    last_cmd = j.last_accept                               # last gen-1 command accepted (acceptance stamp)
    t_f = release(k_f - 1) + 2_900_000                     # between commit k_f - 1 and commit k_f
    if kind == "kill":
        r.event(EV_FAULT_REQ, t_f - 1 * MS, FT_KILL)
        r.event(EV_FAULT_OBS, t_f, FT_KILL)
        r.event(EV_DETECT, t_f, 1)
        t_fence = t_f + 200_000
    else:
        # hang: the planner stops after the last command; commands served as
        # last-good until they expire S after acceptance; t_f = first missed heartbeat
        r.event(EV_FAULT_REQ, t_f - 65 * MS, FT_HANG)
        r.event(EV_FAULT_OBS, t_f, FT_HANG)
        r.event(EV_DETECT, t_f, 2)
        t_fence = (t_f + 300_000) if fence_at_detect else (t_f + int(hb_timeout_ms * MS) + 200_000)
    # controller view: kill -> fence stops the old generation at once;
    # hang -> the last good setpoint is served until it expires S after acceptance
    if kind == "kill" and not omit_fence:
        j.brake(gen=1)
    elif kind == "hang":
        # keep RUNning on the last good command until it expires (acceptance + S), or until the fence when it comes first
        expiry = last_cmd + S_MS * MS
        if fence_at_detect:
            expiry = min(expiry, t_fence)
        while release(j.k) <= expiry:
            j.step(M_RUN, 1, 0.0, 1)
        j.brake(gen=1)
    else:
        j.brake(gen=1)
    if build == BUILD_SHARED or omit_fence:
        j.hold(total - j.k)
        r.goal = (j.th, TH2)
        return r
    # bounded: fence, respawn, alert (gen 2)
    r.event(EV_ALERT, t_f + 2 * MS, 2)
    if kind == "hang":
        r.event(EV_KILL, (t_f + int(hb_timeout_ms * MS)) if fence_at_detect else (t_fence - 200_000), 1)
    r.event(EV_FENCE, t_fence, 2)
    if target:
        r.event(EV_CLEANUP, t_fence + 300_000, 1, 0, 0)    # the supervisor killed the planner uid and a scan found nothing left (Q5 item 1)
        r.event(EV_CEILING, t_fence + 400_000, 2, 1, 0)    # the probe before the respawn
    if not omit_respawn:
        r.event(EV_RESPAWN, t_fence + 500_000, 2)
    t_acc2 = t_fence + int(accept2_ms * MS)
    # hold until the first release at or after acceptance + apply delay
    t_apply = t_acc2 + int(apply_delay_ms * MS)
    while release(j.k) < t_apply:
        j.step(M_HOLD, 0, 0.0, 2)
    j.seq[2] = 0
    j.r.srcrec(1, 2, t_acc2, j.k)
    j.seq[2] = 1
    n = int(round(0.3 / (3.0 * DT)))
    for i in range(n):
        if i and i % 5 == 0:
            j.newsrc(2, release(j.k) - MS)
        j.step(M_RUN, 2, 3.0, 2)
    j.move(100, 0.0, 2, 2)
    j.move(n, -3.0, 2, 2)
    j.hold(total - j.k, gen=2)
    r.goal = (j.th, TH2)
    for c in r.commits():                                  # generation in force at the controller
        if c["stamp"] > t_fence:
            c["gen"] = 2
    return r


def make_run(kind="control", *a, target=False, invalid_accepted=0, class_applied=0, **kw):
    """_make_run plus the target's last word, BOTH builds: the door's counters (DOOR_STATS) and the independent classifier's totals
    (DOOR_CLASS: invalid, valid, applied although called invalid; invalid + valid = received)."""
    r = _make_run(kind, *a, target=target, **kw)
    if target:
        r.event(EV_DOOR_STATS, T0 + r.total * P + MS, invalid_accepted, 100, 400)
        r.event(EV_DOOR_CLASS, T0 + r.total * P + MS, 300, 100, class_applied)
    return r


def add_manifest(r, path, phase=None, offset_ms=0.0, scored=True, phase_stamp=None, dispatch_delay_ms=0.2, dispatch=True):
    """Record the sha256 of the manifest file `path` in the ring (MANIFEST0 and MANIFEST1) and, for a fault trial, the phase the
    injector observed (PHASE_OBS, index of `phase` + 1) `offset_ms` before the fault request.  Moves the FAULT_REQ stamp if given."""
    raw = open(path, "rb").read()
    d = hashlib.sha256(raw).digest()
    a0, b0, c0 = struct.unpack("<IIQ", d[:16])
    a1, b1, c1 = struct.unpack("<IIQ", d[16:])
    r.event(EV_MANIFEST0, T0, a0, b0, c0)
    r.event(EV_MANIFEST1, T0, a1, b1, c1)
    if scored:
        r.flags |= FLAG_MANIFEST
    reqs = r.events(EV_FAULT_REQ)
    if phase and reqs:
        names = [w[0] for w in WAYPOINTS]
        k = names.index(phase)
        # the first command of the waypoint is composed 10 ms into its slice of the plan; the request comes `offset_ms` after it
        stamp = phase_stamp if phase_stamp is not None else T0 + int((PLAN_START_S + sum(w[2] for w in WAYPOINTS[:k]) + 0.010) * CPS)
        reqs[0]["stamp"] = stamp + int(offset_ms * MS)
        tgt = WAYPOINTS[k][1]
        r.event(EV_PHASE_OBS, stamp, k + 1, 7, (tgt[0] & 0xFFFFFFFF) | ((tgt[1] & 0xFFFFFFFF) << 32))
        if dispatch and (r.flags & FLAG_TARGET):        # Q7 item 3: the supervisor's stamp of the successful dispatch, `dispatch_delay_ms` after the request
            r.event(EV_FAULT_DISPATCH, reqs[0]["stamp"] + int(dispatch_delay_ms * MS), reqs[0]["a"], 1, 1)
    return d.hex()


def sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()
