"""The checker must FAIL on injected defects (so it does not pass vacuously).
Rings are produced by the host simulation, then patched byte-wise.
HOST SIMULATION data."""
import importlib.util
import json
import math
import os
import struct
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

HDR, REC = 320, 32
d = mkdir("neg")
print("Checker negative tests (HOST SIMULATION data)")

spec = importlib.util.spec_from_file_location("kc_check", CHECK)
chk = importlib.util.module_from_spec(spec)
spec.loader.exec_module(chk)

# ---- unit checks of the checker's own geometry (independent of the C code)
check(chk.seg_box_dist((-1, .5 - 0.6), (2, .5 - 0.6)) >= 0, "seg_box_dist runs")
BX = chk.BOX
mid = ((BX[0] + BX[2]) / 2, (BX[1] + BX[3]) / 2)
check(chk.seg_box_dist((mid[0] - 1, mid[1]), (mid[0] + 1, mid[1])) == 0.0, "segment through the box: distance 0")
check(abs(chk.seg_box_dist((BX[2] + 0.5, BX[1]), (BX[2] + 0.5, BX[3])) - 0.5) < 1e-12, "parallel segment 0.5 m from the box")
check(abs(chk.seg_box_dist((BX[2] + 1, BX[3] + 1), (BX[2] + 2, BX[3] + 1)) - math.sqrt(2)) < 1e-12, "corner distance")
dt = 0.005
e = math.radians(0.1) / 2 + 6.0 * dt * dt / 8
check(abs(chk.margin_m(dt) - (0.03 + (0.7) * e + 0.3 * e)) < 1e-12, "margin m formula (section 7)")
check(chk.margin_m(0.010) > chk.margin_m(0.005), "m grows with the measured interval")
# link-2 sweep: ends clear, interpolation finds the box (theta2 relative, link 2 moves with both joints)
a, b = (-0.80, -3.10), (-0.80, -1.40)
ca = chk.pose_clearance(*a)[0]
cb = chk.pose_clearance(*b)[0]
n = 400
dmin = min(chk.pose_clearance(a[0], a[1] + (b[1] - a[1]) * i / n)[0] for i in range(n + 1))
check(ca > 0.1 and cb > 0.1 and dmin == 0.0, "checker: link-2 sweep case is clear at both ends and hits in between")
# theta2 is RELATIVE: link 2 absolute angle = theta1 + theta2
el, tip = chk.pose(0.5, -0.5)
check(abs(tip[0] - (0.4 * math.cos(0.5) + 0.3 * math.cos(0.0))) < 1e-12 and abs(tip[1] - 0.4 * math.sin(0.5)) < 1e-12,
      "checker: link 2 absolute angle is theta1 + theta2")

# ---- ring patching helpers
def read(path):
    return bytearray(open(path, "rb").read())

def recs(buf):
    n = struct.unpack_from("<I", buf, 40)[0]
    return [HDR + i * REC for i in range(n)]

def commit_offsets(buf):
    return [o for o in recs(buf) if buf[o + 4] == 0]

def write(buf, name):
    p = os.path.join(d, name)
    open(p, "wb").write(buf)
    return p

def score(buf, name, expect="auto"):
    p = write(buf, name + ".ring")
    return checker(p, os.path.join(d, name + ".json"), "--expect", expect)

hostsim(HOSTSIM, os.path.join(d, "ctl.ring"), "--fault", "none", "--duration", "10", "--run-id", "NEG-ctl")
hostsim(HOSTSIM, os.path.join(d, "kill.ring"), "--fault", "kill", "--fault-phase", "descent", "--fault-offset-ms", "500", "--duration", "15", "--run-id", "NEG-kill")
ctl = read(os.path.join(d, "ctl.ring"))
kill = read(os.path.join(d, "kill.ring"))

j, out = score(ctl, "base", "control")
check(j["result"] == "PASS" and "0 missed" in out, "baseline control run passes and prints 0 missed")

# a) duplicate ID
b = bytearray(ctl)
offs = commit_offsets(b)
b += b[offs[100]:offs[100] + REC]
struct.pack_into("<I", b, 40, struct.unpack_from("<I", ctl, 40)[0] + 1)
j, out = score(b, "dup", "control")
check(j["ids"]["duplicate"] == 1 and j["result"] == "FAIL" and "0 missed" not in out, "duplicate ID: counted, FAIL, no '0 missed'")

# b) dropped records flagged in the header
b = bytearray(ctl)
struct.pack_into("<I", b, 48, 3)
j, out = score(b, "dropped", "control")
check(j["ids"]["dropped"] == 3 and j["result"] == "FAIL" and "0 missed" not in out, "dropped records: FAIL, no '0 missed'")

# c) three commits removed: missing 3 and an interval over 2 P is UNCHECKED
b = bytearray(ctl)
offs = commit_offsets(b)
keep = [o for o in recs(b) if o not in offs[500:503]]
nb = bytearray(b[:HDR])
for o in keep:
    nb += b[o:o + REC]
struct.pack_into("<I", nb, 40, len(keep))
j, out = score(nb, "gap", "control")
check(j["ids"]["missing"] == 3 and j["ids"]["k"] == 3, "3 removed commits: missing 3, k = 3")
check(j["clearance"]["unchecked"] >= 1 and j["clearance"]["outside_envelope"] == 1, "interval over 2 P is UNCHECKED and fails clearance")
check("0 missed" not in out and j["result"] == "FAIL", "gap run: no '0 missed', FAIL")

# d) a late commit
b = bytearray(ctl)
offs = commit_offsets(b)
st = struct.unpack_from("<Q", b, offs[300] + 8)[0]
struct.pack_into("<Q", b, offs[300] + 8, st + 3_000_000)    # +3 ms = 0.6 P
j, out = score(b, "late", "control")
check(j["ids"]["late"] == 1 and j["result"] == "FAIL", "one commit 0.6 P late: late 1, FAIL")

# e) arm driven into the box by the log: penetration measured
b = bytearray(ctl)
offs = commit_offsets(b)
for o in offs[1000:1010]:
    struct.pack_into("<ii", b, o + 20, int(-1.059e6), int(-2.246e6))
j, out = score(b, "box", "control")
check(j["clearance"]["max_penetration_m"] > 0.05 and j["clearance"]["outside_envelope"] == 1 and j["result"] == "FAIL",
      "poses inside the box: penetration measured, FAIL")

# f) joint limit violated
b = bytearray(ctl)
offs = commit_offsets(b)
struct.pack_into("<i", b, offs[200] + 20, int(3.5e6))
j, out = score(b, "joint", "control")
check(j["clearance"]["joint_limit_violations"] >= 1 and j["result"] == "FAIL", "joint limit violation counted, FAIL")

# g) scene declared by the run differs from the checker's scene
b = bytearray(ctl)
struct.pack_into("<d", b, 208, 0.45)
j, out = score(b, "scene", "control")
check(j["scene_matches"] is False and j["result"] == "FAIL", "scene mismatch is reported and fails")

# kill ring: find fence, patch
jk, outk = score(kill, "kill_base")
check(jk["result"] == "PASS", "baseline kill run passes")
fence_stamp = None
for o in recs(kill):
    if kill[o + 4] == 1 and struct.unpack_from("<I", kill, o)[0] == 4:
        fence_stamp = struct.unpack_from("<Q", kill, o + 8)[0]
koffs = commit_offsets(kill)
t_f = None
for o in recs(kill):
    if kill[o + 4] == 1 and struct.unpack_from("<I", kill, o)[0] == 2:
        t_f = struct.unpack_from("<Q", kill, o + 8)[0]

# h) old-generation command applied after fencing
b = bytearray(kill)
n_patched = 0
for o in koffs:
    if struct.unpack_from("<Q", b, o + 8)[0] > fence_stamp and b[o + 6] == 0 and b[o + 7] == 2 and n_patched < 3:
        b[o + 7] = 1
        n_patched += 1
j, out = score(b, "oldgen")
check(n_patched == 3 and j["fault_analysis"]["old_generation_applied_after_fence"] == 3 and j["result"] == "FAIL",
      "old-generation commands after the fence: 3 counted, FAIL")

# i) output above A_max inside the braking window
b = bytearray(kill)
for o in koffs:
    if struct.unpack_from("<Q", b, o + 8)[0] > t_f and b[o + 6] == 1:
        struct.pack_into("<h", b, o + 16, 6500)
        break
j, out = score(b, "amax")
check(j["fault_analysis"]["window_commits_above_amax"] >= 1 and j["result"] == "FAIL", "output above A_max in the braking window: FAIL")

# j) braking declared late: relabel the first 25 BRAKE commits as RUN (braking 'begins' > S + P after t_f)
b = bytearray(kill)
cnt = 0
for o in koffs:
    if struct.unpack_from("<Q", b, o + 8)[0] > t_f and b[o + 6] == 1 and cnt < 25:
        b[o + 6] = 0
        cnt += 1
j, out = score(b, "latebrake")
lines = {l["name"]: l for l in j["lines"]}
check(any((not l["pass"]) and l["name"].startswith("braking begins") for l in j["lines"]) and j["result"] == "FAIL",
      "braking beginning over S + P after t_f: FAIL")

# k) no recovery: drop every commit after the fence that is sourced from generation 2
b = bytearray(kill)
for o in koffs:
    if b[o + 7] == 2:
        b[o + 7] = 0
j, out = score(b, "norecovery")
check(j["fault_analysis"]["restart_ms"] is None and j["result"] == "FAIL", "missing recovery: FAIL")

# l) recovery applied before settled: mark a commit inside the braking window as generation-2 RUN
b = bytearray(kill)
done = False
for o in koffs:
    if struct.unpack_from("<Q", b, o + 8)[0] > fence_stamp + 20_000_000 and b[o + 6] == 1 and not done:
        b[o + 6] = 0
        b[o + 7] = 2
        early_id = struct.unpack_from("<I", b, o)[0]
        done = True
# ring version 2: the early commit must also name a fresh source, so re-point the first generation-2
# SRC record (kind 3) at it; the checker then finds a valid recovery BEFORE settling
for o in recs(b):
    if b[o + 4] == 3 and b[o + 5] == 2:
        struct.pack_into("<I", b, o + 16, early_id)
        break
j, out = score(b, "early")
check(j["fault_analysis"]["recovery_after_settled"] is False and j["result"] == "FAIL", "recovery before settled: FAIL")

# m) a hang run: nothing printed as 0 missed when a release is missing
hostsim(HOSTSIM, os.path.join(d, "hang.ring"), "--fault", "hang", "--fault-phase", "descent", "--fault-offset-ms", "500", "--duration", "15", "--hook-omit", "700")
j, out = checker(os.path.join(d, "hang.ring"), os.path.join(d, "hang.json"))
check(j["ids"]["missing"] == 1 and "0 missed" not in out and j["zero_missed_claim"] is False, "hang run with an omitted commit: never '0 missed'")

sys.exit(finish("Checker-negative"))
