"""Q4 checker changes (items 1, 2, 5, 6, 7, B): every new line is shown to FAIL on a ring built to break it, and to PASS on its
positive control.  Synthetic rings (ringgen.py): this proves the checker's logic, not the simulator and not QNX."""
import importlib.util
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g

D = mkdir("q4")
print("Checker Q4 regression tests (synthetic rings)")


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


SAMPLE = "every commit has a SAMPLE record"
CEIL = "planner priority ceiling"
KILLED = "every kill of a hung planner"
FENCE = "FENCE stamped at detection"
LATER = "no fault observed after the scored one"

# ---- positive controls: a target-flagged kill ring and hang ring, complete
j, _ = cli(g.make_run("kill", "Q4-K", target=True), "k_ok", "kill")
check(j["result"] == "PASS" and passes(j, SAMPLE) and passes(j, CEIL) and passes(j, FENCE) and passes(j, LATER),
      "positive control: a complete target kill ring PASSes (samples, ceiling per generation, fence at detection, nothing later)")
j, _ = cli(g.make_run("hang", "Q4-H", target=True, fence_at_detect=True), "h_ok", "hang")
check(j["result"] == "PASS" and passes(j, KILLED) and passes(j, FENCE) and passes(j, "a hung planner is killed"),
      "positive control: a complete target hang ring (fence at detection, kill reaped) PASSes")

# ---- item 5: SAMPLE records
r = g.make_run("kill", "Q4-S1", target=True)
r.recs = [x for x in r.recs if x["kind"] != 4]
j, _ = cli(r, "s_none", "kill")
check(j["result"] == "FAIL" and fails(j, SAMPLE), "item 5: a target ring without SAMPLE records FAILs")
r = g.make_run("kill", "Q4-S2", target=True)
smp = [x for x in r.recs if x["kind"] == 4]
smp[10]["stamp"] = r.commits()[10]["stamp"] + 1000
j, _ = cli(r, "s_after", "kill")
check(j["result"] == "FAIL" and fails(j, SAMPLE), "item 5: a SAMPLE stamped after its commit FAILs")
r = g.make_run("kill", "Q4-S3", target=True)
smp = [x for x in r.recs if x["kind"] == 4]
r.recs.append(dict(smp[20]))
j, _ = cli(r, "s_dup", "kill")
check(j["result"] == "FAIL" and fails(j, SAMPLE), "item 5: a duplicate SAMPLE FAILs")
# the acceleration check uses the SAMPLE interval, not the commit interval: shorten the sample interval of every second commit
r = g.make_run("control", "Q4-S4", target=True)
j0, _ = cli(r, "s_acc_ok", "control")
check(j0["result"] == "PASS" and j0["accel"]["state_steps_above_amax"] == 0, "item 5 control: the unmodified target control ring PASSes")
r = g.make_run("control", "Q4-S5", target=True)
smp = [x for x in r.recs if x["kind"] == 4]
for i, x in enumerate(smp):
    if i % 2 == 1:
        x["stamp"] -= 2_000_000          # sampled 2 ms earlier than the plant state's bookkeeping assumed; commit stamps untouched
j, _ = cli(r, "s_acc_bad", "control")
check(j["result"] == "FAIL" and j["accel"]["state_steps_above_amax"] > 0,
      "item 5: acceleration implied over the SAMPLE intervals above A_max FAILs although the commit-to-commit intervals look fine")
# a host (non-target) ring without SAMPLE records is still judged on commit stamps (host sim)
r = g.make_run("kill", "Q4-S6")
j, _ = cli(r, "host_ok", "kill")
check(j["result"] == "PASS" and "target_evidence" in j and not j["target_ring"], "a host-simulation ring needs no SAMPLE records")

# ---- items 1 and 2: the ceiling / limits probe per generation
r = g.make_run("kill", "Q4-C1", target=True)
r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_CEILING and x["a"] == 2)]
j, _ = cli(r, "c_gen2", "kill")
check(j["result"] == "FAIL" and fails(j, CEIL), "items 1, 2: no passing probe for generation 2 (respawn) FAILs")
r = g.make_run("kill", "Q4-C2", target=True)
for x in r.recs:
    if x["kind"] == 1 and x["id"] == g.EV_CEILING and x["a"] == 1:
        x["b"] = 0
j, _ = cli(r, "c_fail", "kill")
check(j["result"] == "FAIL" and fails(j, CEIL), "items 1, 2: a failed probe for generation 1 FAILs")
r = g.make_run("kill", "Q4-C3", target=True)
r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_CEILING)]
j, _ = cli(r, "c_none", "kill")
check(j["result"] == "FAIL" and fails(j, CEIL), "items 1, 2: a target bounded ring with no probe at all FAILs")

# ---- item 6: kill and reap checked, fence at detection
r = g.make_run("hang", "Q4-K1", target=True, fence_at_detect=True)
for x in r.recs:
    if x["kind"] == 1 and x["id"] == g.EV_KILL:
        x["b"] = 2                                  # the reap timed out
j, _ = cli(r, "k_bad", "hang")
check(j["result"] == "FAIL" and fails(j, KILLED), "item 6: a kill whose reap failed (KILL event b != 0) FAILs")
r = g.make_run("hang", "Q4-K2", target=True, fence_at_detect=True)
r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_KILL)]
j, _ = cli(r, "k_none", "hang")
check(j["result"] == "FAIL" and fails(j, "a hung planner is killed"), "item 6: a hang trial with no KILL event FAILs")
r = g.make_run("hang", "Q4-K3", target=True)                   # the old behaviour: the fence follows the kill, 250 ms after detection
j, _ = cli(r, "f_late", "hang")
check(fails(j, FENCE), "item 6: a hang fenced 250 ms after detection (after the kill) FAILs the fence-at-detection line")

# ---- item B: the first scored fault; later observations are named
r = g.make_run("kill", "Q4-B1", target=True)
r.event(g.EV_FAULT_OBS, g.T0 + 9 * 1000 * g.MS, g.FT_HANG)
j, _ = cli(r, "later_hang", "kill")
check(j["result"] == "FAIL" and fails(j, LATER) and "hang" in line(j, LATER)["value"] and j["fault"] == "kill" and j["later_fault_observations"] == 1,
      "item B: a kill followed by a second FAULT_OBS (hang) keeps 'kill' as the scored fault and FAILs naming the later one")
r = g.make_run("kill", "Q4-B2", target=True)
r.fault = g.FT_HANG                                              # header says hang, the first observation says kill
j, _ = cli(r, "hdr_mismatch", "kill")
check(j["result"] == "FAIL", "item B: a header fault that differs from the first observation FAILs")

# ---- item 4: zero invalid commands applied, with evidence
DOOR = "zero invalid commands applied"
j, _ = cli(g.make_run("kill", "Q4-D0", target=True), "d_ok", "kill")
check(passes(j, DOOR) and j["target_evidence"]["door_invalid_accepted"] == 0, "item 4: DOOR_STATS says 0 invalid-tagged commands accepted: the line passes")
j, _ = cli(g.make_run("kill", "Q4-D1", target=True, invalid_accepted=1), "d_one", "kill")
check(j["result"] == "FAIL" and fails(j, DOOR), "item 4: a door that accepted ONE invalid-tagged command FAILs the scored verdict")
r = g.make_run("kill", "Q4-D2", target=True)
r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_DOOR_STATS)]
j, _ = cli(r, "d_none", "kill")
check(j["result"] == "FAIL" and fails(j, DOOR), "item 4: no DOOR_STATS record (no evidence) FAILs, absence is not a pass")
r = g.make_run("kill", "Q4-D3", target=True)
r.event(g.EV_DOOR_STATS, g.T0 + 99 * g.MS, 0, 1, 1)
j, _ = cli(r, "d_two", "kill")
check(j["result"] == "FAIL" and fails(j, DOOR), "item 4: two DOOR_STATS records FAIL (exactly one)")
r = g.make_run("kill", "Q4-D4", target=True)
for sr in r.srcs()[:1]:
    sr["id"] |= 0x80000000
j, _ = cli(r, "d_src", "kill")
check(j["result"] == "FAIL" and fails(j, DOOR), "item 4: an applied command (SRC) carrying the invalid tag FAILs even when the door's counter says 0")

# ---- item D: --repeat is a demo option
r = g.make_run("kill", "Q4-R1", target=True)
r.flags |= g.FLAG_REPEAT
j, _ = cli(r, "rep", "kill")
check(j["result"] == "FAIL" and fails(j, "the plan was run once"), "item D: a ring made with --repeat FAILs")

# ---- item 3: the manifest
import hashlib
MF = os.path.join(D, "trial.kcm")
MTEXT = "kcm 1\nrun_id=Q4-M\nbuild=bounded\nperiod_ms=5\nduration_s=7.5\nseed=7\nplan=builtin\nfault=kill\nphase=descent\noffset_ms=400\nscored=1\n"
open(MF, "w", newline="").write(MTEXT)


def mring(name, phase="descent", offset=400.0, **kw):
    r = g.make_run("kill", name, target=True, seed=7, **kw)
    for x in r.events(g.EV_FAULT_REQ):
        pass
    g.add_manifest(r, MF, phase=phase, offset_ms=offset)
    return r


MANI = "the trial manifest's hash is in the ring"
j, rr = cli(mring("Q4-M"), "m_ok", "kill", "--manifest", MF)
check(j["result"] == "PASS" and all(l["pass"] for l in j["lines"] if "manifest" in l["name"] or "injector" in l["name"] or "recorded fault request" in l["name"] or "offset" in l["name"]),
      "item 3: a kill ring from the manifest passes every manifest line (hash, identity, fault, phase, offset)")
r_edit = mring("Q4-M")                                              # the ring records the hash of the original file ...
open(MF, "w", newline="").write(MTEXT.replace("offset_ms=400", "offset_ms=401"))      # ... which is edited afterwards
j, _ = cli(r_edit, "m_edit", "kill", "--manifest", MF)
check(j["result"] == "FAIL" and fails(j, "the manifest file's sha256 equals"), "item 3: a manifest edited after the run (different bytes) FAILs the hash line")
open(MF, "w", newline="").write(MTEXT)
r = g.make_run("kill", "Q4-M2", target=True, seed=7)
r.flags |= g.FLAG_MANIFEST
j, _ = cli(r, "m_missing", "kill")
check(j["result"] == "FAIL" and fails(j, MANI), "item 3: a ring that says it ran from a scored manifest but carries no hash FAILs")
j, _ = cli(mring("Q4-M3", phase="lift"), "m_phase", "kill", "--manifest", MF)
check(j["result"] == "FAIL" and fails(j, "the injector observed the manifest's phase"), "item 3: the injector saw 'lift' while the manifest says 'descent': FAIL")
j, _ = cli(mring("Q4-M4", offset=900.0), "m_off", "kill", "--manifest", MF)
check(j["result"] == "VOID" and j.get("offset_in_tolerance") is False, "item 3 (Q6): the request 900 ms after the phase while the manifest says 400 ms: VOID by the offset rule (it is no longer a FAIL)")
r = mring("Q4-M5")
r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_PHASE_OBS)]
j, _ = cli(r, "m_nophase", "kill", "--manifest", MF)
check(j["result"] == "FAIL" and fails(j, "the injector observed the manifest's phase"), "item 3: no PHASE_OBS record (a clock-time injection) FAILs")
r = mring("Q4-OTHER")
j, _ = cli(r, "m_run", "kill", "--manifest", MF)
check(j["result"] == "FAIL" and fails(j, "the ring's run, build, period, length and seed"), "item 3: a ring of another run than the manifest names FAILs the identity line")

sys.exit(finish("Checker-Q4"))
