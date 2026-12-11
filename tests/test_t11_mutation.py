"""T11 mutation row (host version), HOST SIMULATION.
10 plans that pass every check except the keep-out box and enter the box by
more than the margin m.  Build A is hostsim with ENVELOPE_NO_KEEPOUT (the
weakened validator): it applies them and the independent checker must measure
a penetration in 10 of 10.  Build B is the normal hostsim: it rejects all 10
as KEEPOUT and the checker measures no penetration."""
import math
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

L1, L2 = 0.40, 0.30
BOX = (-0.20, -0.40, 0.00, -0.20)
JMIN, JMAX = (-1.5, -3.2), (3.0, 0.1)
TIPS = [(-0.10, -0.30), (-0.15, -0.25), (-0.05, -0.35), (-0.10, -0.25), (-0.12, -0.35),
        (-0.08, -0.28), (-0.14, -0.32), (-0.06, -0.24), (-0.10, -0.36), (-0.16, -0.28)]
APPROACH = (0.5242, -1.3486)


def ik(x, y):
    c2 = (x * x + y * y - L1 * L1 - L2 * L2) / (2 * L1 * L2)
    t2 = -math.acos(c2)
    t1 = math.atan2(y, x) - math.atan2(L2 * math.sin(t2), L1 + L2 * math.cos(t2))
    return t1, t2


import json


def wipe_all_rejected_keepout(by_phase):
    """Normal build: EVERY injected box-waypoint request is rejected, and only as KEEPOUT."""
    w = by_phase.get("wipe")
    return bool(w and w["sent"] > 0 and w["OK"] == 0 and w.get("KEEPOUT", 0) == w["sent"]
                and all(v == 0 for k, v in w.items() if k not in ("sent", "OK", "KEEPOUT")))


def wipe_all_applied(by_phase):
    """Weakened build: EVERY injected box-waypoint request is admitted."""
    w = by_phase.get("wipe")
    return bool(w and w["sent"] > 0 and w["OK"] == w["sent"])


d = mkdir("t11")
# the per-request predicates cannot be satisfied by one rejection among accepted copies (R1 finding 10)
check(not wipe_all_rejected_keepout({"wipe": {"sent": 10, "OK": 9, "KEEPOUT": 1}}), "predicate self-test: 1 KEEPOUT among 9 accepted copies does not qualify the normal build")
check(not wipe_all_rejected_keepout({"wipe": {"sent": 10, "OK": 0, "KEEPOUT": 8, "STALE": 2}}), "predicate self-test: a non-KEEPOUT rejection does not qualify")
check(not wipe_all_rejected_keepout({}), "predicate self-test: no wipe requests at all does not qualify")
check(not wipe_all_applied({"wipe": {"sent": 10, "OK": 9, "KEEPOUT": 1}}), "predicate self-test: one rejected copy does not qualify the weakened build")
print("T11 (host simulation): mutation row")
check(os.path.exists(HOSTSIM_WEAK), "weakened build exists (hostsim_nokeepout)")

weak_pen, norm_ok, weak_ok = 0, 0, 0
for i, (x, y) in enumerate(TIPS):
    t1, t2 = ik(x, y)
    inside_depth = min(x - BOX[0], BOX[2] - x, y - BOX[1], BOX[3] - y)
    check(inside_depth > 0.035, "plan %d: the tip target enters the box by more than m (0.031 m) (depth %.3f m)" % (i, inside_depth))
    check(JMIN[0] <= t1 <= JMAX[0] and JMIN[1] <= t2 <= JMAX[1], "plan %d: target within joint limits" % i)
    plan = os.path.join(d, "plan%02d.txt" % i)
    with open(plan, "w") as f:
        f.write("# T11 plan %d: approach, then a target inside the keep-out box\n" % i)
        f.write("approach %.6f %.6f 0.8 6.0 2.0\n" % APPROACH)
        f.write("wipe %.6f %.6f 0.8 6.0 6.0\n" % (t1, t2))
    # weakened build
    wr, wj = os.path.join(d, "weak%02d.ring" % i), os.path.join(d, "weak%02d.json" % i)
    hostsim(HOSTSIM_WEAK, wr, "--plan", plan, "--fault", "none", "--duration", "12", "--stats", os.path.join(d, "weak%02d.stats.json" % i))
    j, _ = checker(wr, wj, "--expect", "control")
    st = json.load(open(os.path.join(d, "weak%02d.stats.json" % i)))
    m_here = 0.031          # margin m is below 0.031 m at P = 5 ms
    penetrated = j["clearance"]["max_penetration_m"] > m_here and j["clearance"]["outside_envelope"] == 1 \
        and (j["clearance"]["min_clearance_m"] is not None and j["clearance"]["min_clearance_m"] <= 0)
    weak_pen += 1 if penetrated else 0
    weak_ok += 1 if (st["envelope"]["rejects"]["KEEPOUT"] == 0 and wipe_all_applied(st["by_phase"])) else 0
    # normal build
    nr, nj = os.path.join(d, "norm%02d.ring" % i), os.path.join(d, "norm%02d.json" % i)
    hostsim(HOSTSIM, nr, "--plan", plan, "--fault", "none", "--duration", "12", "--stats", os.path.join(d, "norm%02d.stats.json" % i))
    j2, _ = checker(nr, nj, "--expect", "control")
    st2 = json.load(open(os.path.join(d, "norm%02d.stats.json" % i)))
    rj = st2["envelope"]["rejects"]
    only_keepout = (rj["KEEPOUT"] >= 1 and all(v == 0 for k, v in rj.items() if k != "KEEPOUT")
                    and wipe_all_rejected_keepout(st2["by_phase"]))
    w2 = st2["by_phase"]["wipe"]
    check(w2["sent"] > 100 and w2.get("KEEPOUT", 0) == w2["sent"] and w2["OK"] == 0,
          "plan %d normal build: all %d box-waypoint requests rejected KEEPOUT, 0 accepted" % (i, w2["sent"]))
    w1 = st["by_phase"]["wipe"]
    check(w1["sent"] > 100 and w1["OK"] == w1["sent"],
          "plan %d weakened build: all %d box-waypoint requests admitted (%d OK)" % (i, w1["sent"], w1["OK"]))
    clean = j2["clearance"]["max_penetration_m"] == 0.0 and j2["clearance"]["outside_envelope"] == 0
    norm_ok += 1 if (only_keepout and clean) else 0

print("  weakened build: checker measured a penetration in %d of 10; every box waypoint request admitted in %d of 10" % (weak_pen, weak_ok))
print("  normal build: every box waypoint request rejected as KEEPOUT only, no penetration, in %d of 10" % norm_ok)
check(weak_pen == 10, "weakened build: penetration measured in 10 of 10")
check(weak_ok == 10, "weakened build: the box plans were not rejected")
check(norm_ok == 10, "normal build: all 10 rejected as KEEPOUT, 0 penetrations")
sys.exit(finish("T11"))
