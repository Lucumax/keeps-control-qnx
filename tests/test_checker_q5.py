"""Q5 checker changes (items 1, 2, 3, 7, B, D): every new line is shown to FAIL on a ring built to break it, and to PASS on its
positive control.  Synthetic rings (ringgen.py): this proves the checker's logic, not the simulator and not QNX."""
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g

D = mkdir("q5")
print("Checker Q5 regression tests (synthetic rings)")


def cli(ring, name, expect, *extra):
    p = ring.write(os.path.join(D, name + ".ring"))
    jp = os.path.join(D, name + ".json")
    if os.path.exists(jp):
        os.remove(jp)
    r = run([PY, "-I", CHECK, p, "--json", jp, "--expect", expect, *extra])
    return (json.load(open(jp)) if os.path.exists(jp) else None), r


def line(j, start):
    return next((l for l in j["lines"] if l["name"].startswith(start)), None)


def passes(j, start):
    l = line(j, start)
    return l is not None and l["pass"]


def fails(j, start):
    l = line(j, start)
    return l is not None and not l["pass"]


CLEAN = "after every planner loss the planner uid's processes were killed"
CLASS = "the door's own classifier called NO applied command invalid"
SAW = "the classifier saw every request"
SEQ = "applied commands carry sequence numbers"
FENCE = "every FENCE was published"
DOOR = "zero invalid commands applied"

# ---- positive controls
j, _ = cli(g.make_run("kill", "Q5-K", target=True), "k_ok", "kill")
check(j["result"] == "PASS" and passes(j, CLEAN) and passes(j, CLASS) and passes(j, SAW) and passes(j, SEQ) and passes(j, FENCE),
      "positive control: a complete bounded target kill ring PASSes every Q5 line")
j, _ = cli(g.make_run("hang", "Q5-HS", build=g.BUILD_SHARED, target=True), "hs_ok", "hang")
check(passes(j, CLASS) and passes(j, SAW) and passes(j, SEQ) and passes(j, DOOR),
      "positive control: the shared build's target ring carries and passes the same door evidence (both builds)")

# ---- item 1: respawn only after verified cleanup
r = g.make_run("kill", "Q5-C1", target=True)
r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_CLEANUP)]
j, _ = cli(r, "c_none", "kill")
check(j["result"] == "FAIL" and fails(j, CLEAN), "item 1: a respawn with no verified cleanup before it FAILs")
r = g.make_run("kill", "Q5-C2", target=True)
for x in r.events(g.EV_CLEANUP):
    x["b"] = 1                                                   # a process of the planner's uid survived the scan
j, _ = cli(r, "c_survivor", "kill")
check(j["result"] == "FAIL" and fails(j, CLEAN), "item 1: a cleanup that left a survivor FAILs (and so does the respawn after it)")
r = g.make_run("kill", "Q5-C3", target=True)
for x in r.events(g.EV_CLEANUP):
    x["b"] = 0xFFFFFFFF                                          # the scan itself failed
j, _ = cli(r, "c_scanfail", "kill")
check(j["result"] == "FAIL" and fails(j, CLEAN), "item 1: a scan that could not run is not a verified cleanup")

# ---- item 7: a fence whose in-flight commit outlasted the wait
r = g.make_run("kill", "Q5-F", target=True)
for x in r.events(g.EV_FENCE):
    x["b"] = 1
j, _ = cli(r, "f_inflight", "kill")
check(j["result"] == "FAIL" and fails(j, FENCE), "item 7: a FENCE flagged 'commit still in flight' fails the trial")

# ---- item 3: the door's independent classifier, both builds
for build, nm, ex in ((g.BUILD_BOUNDED, "b", "kill"), (g.BUILD_SHARED, "s", "hang")):
    r = g.make_run(ex, "Q5-D1" + nm, build=build, target=True, class_applied=1)
    j, _ = cli(r, "d_applied_" + nm, ex)
    check(j["result"] == "FAIL" and fails(j, CLASS), "item 3 (%s): one applied command the classifier called invalid FAILs" % nm)
    r = g.make_run(ex, "Q5-D2" + nm, build=build, target=True)
    r.event(g.EV_INVALID_APPLIED, g.T0 + 5 * g.MS, 0, 3, g.T0)
    j, _ = cli(r, "d_event_" + nm, ex)
    check(j["result"] == "FAIL" and fails(j, CLASS), "item 3 (%s): an INVALID_APPLIED event FAILs even if the totals say 0" % nm)
    r = g.make_run(ex, "Q5-D3" + nm, build=build, target=True)
    r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_DOOR_CLASS)]
    j, _ = cli(r, "d_nocls_" + nm, ex)
    check(j["result"] == "FAIL" and fails(j, CLASS), "item 3 (%s): a target ring without DOOR_CLASS FAILs (the evidence, not its absence)" % nm)
    r = g.make_run(ex, "Q5-D4" + nm, build=build, target=True)
    for x in r.events(g.EV_DOOR_CLASS):
        x["a"] = 5                                               # the classifier saw fewer requests than the door received
    j, _ = cli(r, "d_short_" + nm, ex)
    check(j["result"] == "FAIL" and fails(j, SAW), "item 3 (%s): classified requests fewer than received FAILs" % nm)

# the untagged sequence-zero request: a sequence-check mutant applies it, and nothing in the old tag-based evidence shows it
r = g.make_run("kill", "Q5-S0", target=True)
r.srcrec(0, 1, g.T0 + 50 * g.MS, 30)
j, _ = cli(r, "seq_zero", "kill")
check(j["result"] == "FAIL" and fails(j, SEQ) and passes(j, DOOR), "item 3: an applied command with sequence 0 and NO tag FAILs the sequence line (the old tag check passes it)")
r = g.make_run("kill", "Q5-S1", target=True)
s1 = r.srcs()
s1[3]["id"] = s1[2]["id"]                                        # a repeated sequence number in one generation
j, _ = cli(r, "seq_repeat", "kill")
check(j["result"] == "FAIL" and fails(j, SEQ), "item 3: a repeated sequence number within a generation FAILs")

# ---- item B: the first scored fault is the first OBSERVED one (record order), not the earliest stamp
r = g.make_run("flood", "Q5-B", target=True, flood=(1900, 1000, 21000))
t_flood = r.events(g.EV_FAULT_OBS)[0]["stamp"]
r.event(g.EV_FAULT_OBS, t_flood - 300 * g.MS, g.FT_HANG)         # a hang's deadline, BACKDATED, recorded after the flood
j, _ = cli(r, "b_order", "flood")
check(j["fault"] == "flood" and j["later_fault_observations"] == 1 and j["header_fault"] == "flood" and fails(j, "no fault observed after"),
      "item B: a flood recorded first and a backdated hang deadline recorded second: the scored fault stays the flood, the hang is named")

# ---- item 2: the phase is the plan's own waypoint
import hashlib
MF = os.path.join(D, "trial.kcm")
MTEXT = "kcm 1\nrun_id=Q5-M\nbuild=bounded\nperiod_ms=5\nduration_s=7.5\nseed=7\nplan=builtin\nfault=kill\nphase=descent\noffset_ms=400\nscored=1\n"
open(MF, "w", newline="").write(MTEXT)


def mring(name, **kw):
    r = g.make_run("kill", name, target=True, seed=7)
    g.add_manifest(r, MF, phase="descent", offset_ms=400.0, **kw)
    return r


TGT = "the observed command's target is the named waypoint's"
SLICE = "the observed command lies in the named waypoint's slice"
j, _ = cli(mring("Q5-M"), "m_ok", "kill", "--manifest", MF)
check(j["result"] == "PASS" and passes(j, TGT) and passes(j, SLICE) and j["manifest_verified"], "item 2: a ring from the manifest passes, with the waypoint binding lines, and its manifest is VERIFIED")
r = mring("Q5-M2")
for x in r.events(g.EV_PHASE_OBS):
    x["c"] = (524200 & 0xFFFFFFFF) | ((-1348600 & 0xFFFFFFFF) << 32)      # the approach waypoint's target, named descent
j, _ = cli(r, "m_target", "kill", "--manifest", MF)
check(j["result"] == "FAIL" and fails(j, TGT) and not j["manifest_verified"], "item 2: an observed target that is not the named waypoint's FAILs, and the manifest is not verified")
r = mring("Q5-M4", phase_stamp=g.T0 + int(0.9 * g.CPS))                    # 0.4 s into the plan: still the approach waypoint
j, _ = cli(r, "m_slice2", "kill", "--manifest", MF)
check(j["result"] == "FAIL" and fails(j, SLICE), "item 2: the first command of 'descent' observed while the plan is still in 'approach': FAIL")
r = mring("Q5-M5", phase_stamp=g.T0 + int(4.5 * g.CPS))                    # 4.0 s into the plan: the lift/carry waypoints
j, _ = cli(r, "m_slice3", "kill", "--manifest", MF)
check(j["result"] == "FAIL" and fails(j, SLICE), "item 2: the same command observed while the plan is in 'lift': FAIL")

# ---- item 2: a flood must start between 2 s and 8 s
r = g.make_run("flood", "Q5-FL", target=True, flood=(1900, 1000, 21000))
for x in r.events(g.EV_FAULT_OBS) + r.events(g.EV_FAULT_REQ):
    x["stamp"] = g.T0 + 1_000_000_000                                       # 1 s after t0
j, _ = cli(r, "fl_early", "flood")
check(fails(j, "the flood starts between 2 s and 8 s") and not j.get("flood_start_in_window", True), "item 2: a flood that starts 1 s into the run FAILs the window line")
j, _ = cli(g.make_run("flood", "Q5-FL2", target=True, flood=(1900, 1000, 21000)), "fl_ok", "flood")
check(passes(j, "the flood starts between 2 s and 8 s") and j["flood_start_in_window"], "item 2: a flood 2.5 s into the run passes it")

# ---- item 2: --manifest-dir; a ring without its manifest is UNSCORED
MD = os.path.join(D, "mdir")
os.makedirs(MD, exist_ok=True)
for f in os.listdir(MD):
    os.remove(os.path.join(MD, f))
rp = mring("Q5-M").write(os.path.join(D, "md_ring1.ring"))
rq = g.make_run("control", "Q5-NOM", target=True, seed=3).write(os.path.join(D, "md_ring2.ring"))
open(os.path.join(MD, "Q5-M.kcm"), "w", newline="").write(MTEXT)
jp = os.path.join(D, "md.json")
r = run([PY, "-I", CHECK, rp, rq, "--scored", "--prereg", frozen_prereg(5), "--manifest-dir", MD, "--json", jp])
jj = json.load(open(jp))
res = {x["run_id"]: x for x in jj["runs"]}
check(res["Q5-M"]["manifest_verified"] and not res["Q5-NOM"]["manifest_verified"], "item 2: --manifest-dir verifies the ring that has its manifest and not the one that has none")
check(not jj["aggregate"]["scored"] and any("no verified manifest" in p and "Q5-NOM" in p for p in jj["aggregate"]["problems"]), "item 2: the ring without a manifest is named in the UNSCORED reasons")

sys.exit(finish("Checker-Q5"))
