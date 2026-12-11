"""Regression tests for the checker findings of external review R2 (items 1, 2, 3, 4, 7, 8).
Synthetic rings (ringgen.py) and fabricated per-ring results for the matrix logic: no
binary built from target/ or host/ is run.  SYNTHETIC data: it proves the checker's
logic, not the simulator and not QNX.  Written BEFORE the fixes (H21): against the R2
snapshot of host/check.py these checks fail; after the fixes they pass."""
import copy
import importlib.util
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g

D = mkdir("r2")
print("Checker R2 regression tests (synthetic rings)")

spec = importlib.util.spec_from_file_location("kc_check_r2", CHECK)
ck = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ck)


def cli(rings, *extra, jname="out.json"):
    jp = os.path.join(D, jname)
    if os.path.exists(jp):
        os.remove(jp)
    r = run([PY, "-I", CHECK, *rings, "--json", jp, *extra])
    j = json.load(open(jp)) if os.path.exists(jp) else None
    return r.returncode, j, r.stdout, r.stderr


def score(ring, name, expect, *extra):
    return cli([ring.write(os.path.join(D, name + ".ring"))], "--expect", expect, *extra)


def line(j, start):
    return next((l for l in j["lines"] if l["name"].startswith(start)), None)


def line_ok(j, start):
    l = line(j, start)
    return l is not None and l["pass"]


# ---------------------------------------------------------------- item 1: controller generation vs source generation
def gen2_src(r):
    return [s for s in r.srcs() if s["gen"] == 2][0]


r = g.make_run("kill", "R2-1a")
for c in r.commits():
    if c["mode"] == g.M_RUN and c["src"] == 2:
        c["gen"] = 1                                   # the controller was still in generation 1, the command is generation 2
rc, j, out, _ = score(r, "r2_1a", "kill")
check(j["result"] == "FAIL" and j["provenance"]["inconsistent"] > 0 and j["fault_analysis"]["restart_ms"] is None,
      "item 1: commit generation 1 sourced from a generation-2 command (older controller than command): FAIL, no recovery")
r = g.make_run("kill", "R2-1b")
for c in r.commits():
    if c["mode"] == g.M_RUN and c["src"] == 2:
        c["gen"] = 3                                   # the controller is ahead of the command: also a mismatch
rc, j, out, _ = score(r, "r2_1b", "kill")
check(j["result"] == "FAIL" and j["provenance"]["inconsistent"] > 0, "item 1: commit generation 3 sourced from a generation-2 command: FAIL")
rc, j, out, _ = score(g.make_run("kill", "R2-1ok"), "r2_1ok", "kill")
check(j["result"] == "PASS" and j["provenance"]["inconsistent"] == 0, "item 1 control: the normal kill ring still passes")

# ---------------------------------------------------------------- item 7: duplicate SRC, SRC across HOLD
r = g.make_run("kill", "R2-7a")
s = gen2_src(r)
dup = dict(s)
dup["id"] = s["id"] + 1                                 # a second SRC for the same apply ID (other sequence number)
dup["stamp"] = s["stamp"] + 1_000
r.recs.append(dup)
rc, j, out, _ = score(r, "r2_7a", "kill")
check(j["result"] == "FAIL" and j["provenance"]["duplicate_src"] >= 1, "item 7: two SRC records for one apply ID: hard error, FAIL")
check(not line_ok(j, "SRC records"), "item 7: the duplicate has its own failing line")
r = g.make_run("kill", "R2-7a2")
r.recs.append(dict(gen2_src(r)))                         # byte-identical duplicate
rc, j, out, _ = score(r, "r2_7a2", "kill")
check(j["result"] == "FAIL" and j["provenance"]["duplicate_src"] >= 1, "item 7: an identical duplicate SRC is also a hard error")

r = g.make_run("kill", "R2-7b")
s = gen2_src(r)
first_run = next(c for c in r.commits() if c["mode"] == g.M_RUN and c["src"] == 2)
s["apply"] = first_run["id"] - 3                         # the SRC sits in the HOLD before the segment and "carries" into RUN
rc, j, out, _ = score(r, "r2_7b", "kill")
check(j["result"] == "FAIL" and j["provenance"]["no_source"] > 0 and (j["fault_analysis"]["restart_ms"] is None or j["fault_analysis"]["restart_ms"] > 157.2),
      "item 7: an SRC from before HOLD does not source a new RUN segment: FAIL, and the carried-over commits are not the recovery")
rc, j, out, _ = score(g.make_run("control", "R2-7c"), "r2_7c", "control")
check(j["result"] == "PASS" and j["provenance"]["no_source"] == 0, "item 7 control: a normal control ring (SRC at every segment start) passes")

# ---------------------------------------------------------------- item 2: no 1 percent acceleration tolerance
check(not hasattr(ck, "ACC_REL_TOL"), "item 2: the 1 percent acceleration tolerance constant is gone")
check(getattr(ck, "TIMING_UNC_S", -1) == 0.0, "item 2: the acceleration is computed from the measured stamps exactly (timing uncertainty 0)")
CPS, P = 10 ** 9, 5_000_000


def two(dt_s, om1):
    cs = [{"stamp": 0, "th": (0.7, -1.2), "om": (0.0, 0.0)},
          {"stamp": int(round(dt_s * CPS)), "th": (0.7, -1.2), "om": (om1, 0.0)}]
    return ck.keepout_scan(cs, CPS, P)[0]


# 5 ms: a step of 0.0304 rad/s implies 6.08 rad/s^2; the old 1 percent tolerance admitted it
check(two(0.005, 0.0304)[4] and two(0.005, 0.0304)[5] == "accel", "item 2: 6.08 rad/s^2 over a measured 5 ms is UNCHECKED (accel)")
check(not two(0.005, 0.0300)[4], "item 2: exactly A_max over 5 ms stays checked")
# 8 ms: the old 1 percent was 80 us of timing
check(two(0.008, 0.0485)[4] and two(0.008, 0.0485)[5] == "accel", "item 2: 6.06 rad/s^2 over a measured 8 ms is UNCHECKED (the 1 percent rule admitted it)")
check(two(0.008, 0.0482)[4], "item 2: 6.025 rad/s^2 over a measured 8 ms is UNCHECKED")
check(not two(0.008, 0.0480)[4], "item 2: exactly A_max over 8 ms stays checked")
# the host simulator's own saturated braking with its stamp jitter (20 us short) is not flagged
check(not two(0.00498, 0.0300)[4], "item 2: the simulator's saturated braking with a stamp 20 us short stays checked")
# the margin m uses the measured interval (plus the stated uncertainty, zero)
a_ = two(0.005, 0.0)
d0 = ck.pose_clearance(0.7, -1.2)[0]
check(abs(a_[2] - (d0 - ck.margin_m(0.005))) < 1e-12, "item 2: the clearance margin m is computed for the measured interval")
# if the maintainer freezes a non-zero uncertainty it is carried into BOTH the margin and the acceleration test
u0 = getattr(ck, "TIMING_UNC_S", 0.0)
ck.TIMING_UNC_S = 25e-6
try:
    b_ = two(0.005, 0.0)
    check(abs(b_[2] - (d0 - ck.margin_m(0.005 + 25e-6))) < 1e-12 and b_[2] < a_[2], "item 2: a non-zero uncertainty enlarges m (carried into the margin)")
    check(not two(0.008, 0.0482)[4] and two(0.008, 0.0485)[4], "item 2: ... and moves the acceleration limit to A_max over dt + U (6.025 admitted, 6.06 still not)")
finally:
    ck.TIMING_UNC_S = u0
# end to end through the CLI: one over-fast interval fails the run
r = g.make_run("control", "R2-2cli")
cs = r.commits()
cs[41]["stamp"] += 3_000_000                            # interval 40 -> 41 measured as 8 ms
cs[41]["om"] = (485, 0)                                  # 6.06 rad/s^2 over 8 ms
cs[42]["om"] = (485, 0)
cs[42]["stamp"] += 3_000_000                             # ... and keep 41 -> 42 at 5 ms with no step
rc, j, out, _ = score(r, "r2_2cli", "control")
check(j["clearance"]["unchecked_by_reason"]["accel"] >= 1 and j["result"] == "FAIL", "item 2: end to end, the over-fast interval is UNCHECKED and the run FAILS")
check(j["clearance"].get("timing_uncertainty_s") == 0.0, "item 2: the JSON states the timing uncertainty used (0: exact)")

# ---------------------------------------------------------------- item 3: shared hang and flood misses are findings
def shared_with_misses(kind, name):
    r = g.make_run(kind, name, build=g.BUILD_SHARED, flood=(1900, 990, 20000) if kind == "flood" else (0, 0, 0))
    cs = r.commits()
    cs[150]["stamp"] += 3_000_000                       # a late commit (0.6 P)
    r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == 160)]      # and a missing release
    return r


for kind in ("hang", "flood"):
    rc, j, out, _ = score(shared_with_misses(kind, "R2-3s-" + kind), "r2_3s_" + kind, kind)
    check(j["build"] == "shared" and j["result"] == "PASS" and rc == 0,
          "item 3: shared %s with 1 late and 1 missing release: PASS (published as observed), exit 0" % kind)
    check(j["ids"]["late"] == 1 and j["ids"]["missing"] == 1 and j["ids"]["k"] == 1, "item 3: shared %s: the counts are still reported (late 1, missing 1)" % kind)
    fl = [l for l in j["lines"] if l.get("finding")]
    check(len([l for l in fl if not l["pass"]]) >= 2 and len(j.get("findings", [])) >= 2,
          "item 3: shared %s: the misses are listed as findings" % kind)
    check("0 missed" not in out and "FINDING" in out, "item 3: shared %s: summary prints FINDING and never '0 missed'" % kind)
    b = g.make_run(kind, "R2-3b-" + kind, build=g.BUILD_BOUNDED, flood=(1900, 990, 20000) if kind == "flood" else (0, 0, 0))
    b.commits()[150]["stamp"] += 3_000_000
    b.recs = [x for x in b.recs if not (x["kind"] == 0 and x["id"] == 160)]
    rc, j, out, _ = score(b, "r2_3b_" + kind, kind)
    check(j["build"] == "bounded" and j["result"] == "FAIL" and rc == 1 and not j.get("findings"),
          "item 3: bounded %s with the same misses: FAIL (unchanged), no findings" % kind)

# the findings are the misses only: a hard error still fails a shared build
r = shared_with_misses("hang", "R2-3c")
r.missed(170, g.release(170) + 6_000_000)                 # a commit AND a MISSED record for ID 170
rc, j, out, _ = score(r, "r2_3c", "hang")
check(j["result"] == "FAIL" and not line_ok(j, "conflicting release records"), "item 3: shared hang with a conflicting record: still FAIL (a hard error, not a miss)")
r = shared_with_misses("hang", "R2-3d")
r.dropped = 3
rc, j, out, _ = score(r, "r2_3d", "hang")
check(j["result"] == "FAIL", "item 3: shared hang with dropped ring records: still FAIL (lost evidence, not a miss)")
rc, j, out, _ = score(g.make_run("flood", "R2-3e", build=g.BUILD_SHARED, flood=(1900, 1011, 20000)), "r2_3e", "flood")
check(j["result"] == "FAIL" and not line_ok(j, "accepted during the flood"), "item 3: shared flood over the bucket bound: still FAIL")
rc, j, out, _ = score(g.make_run("flood", "R2-3f", build=g.BUILD_SHARED, flood=(1000, 500, 20000)), "r2_3f", "flood")
check(j["result"] == "FAIL" and not line_ok(j, "flood exposure:"), "item 3: shared flood without the exposure: still FAIL")


# ---------------------------------------------------------------- item 4: the scored matrix
# the fixtures (fake rows, matrix_results, agg) live in test_checker_r2_lib.py, shared with test_checker_q6.py
from test_checker_r2_lib import PHASE_ROT, fake, matrix_results, agg

a = agg(matrix_results())
check(a["scored"] and a["pass"] and not a["problems"], "item 4: the full matrix (both builds, 60 s, matched seeds and plans) is SCORED and passes")
a = agg(matrix_results(builds=("bounded",)))
check(not a["scored"] and not a["pass"] and any("shared" in p for p in a["problems"]), "item 4: a bounded-only matrix is UNSCORED (the shared build is missing)")
a = agg(matrix_results(builds=("shared",)))
check(not a["scored"] and any("bounded" in p for p in a["problems"]), "item 4: a shared-only matrix is UNSCORED")
a = agg(matrix_results(dur=7.5))
check(not a["scored"] and any("60 s" in p for p in a["problems"]), "item 4: 7.5 s trials are never scored (60 s required)")
a = agg(matrix_results(dur=60.4))
check(a["scored"], "item 4: a trial within half a second of 60 s counts")
a = agg(matrix_results(dur=61.0))
check(not a["scored"], "item 4: a 61 s trial does not")
a = agg(matrix_results(synthetic=True))
check(not a["scored"] and any("synthetic" in p for p in a["problems"]), "item 4: synthetic rings are never scored")
a = agg(matrix_results(seed=None))
check(not a["scored"] and any("seed" in p for p in a["problems"]), "item 4: rings that do not record seed and plan cannot be matched: UNSCORED")
a = agg(matrix_results(ver=1))
check(not a["scored"], "item 4: ring version 1 is never scored")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] == "kill" and r_["trial"]["seed"] == 204:
        r_["trial"]["seed"] = 9003                            # the shared build ran a different seed for one kill
a = agg(rs)
check(not a["scored"] and any("not matched" in p and "kill" in p for p in a["problems"]), "item 4: a kill trial whose seed differs between the builds: UNSCORED (not matched)")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] == "hang":
        r_["trial"]["plan"] = 8
a = agg(rs)
check(not a["scored"] and any("hang" in p for p in a["problems"]), "item 4: different plans between the builds: UNSCORED")
rs = matrix_results()
rs = [r_ for r_ in rs if not (r_["build"] == "shared" and r_["cell"] == "flood" and r_["run_id"].endswith("009"))]
a = agg(rs)
check(not a["scored"] and any("flood" in p for p in a["problems"]), "item 4: nine shared flood trials against ten: UNSCORED")
rs = matrix_results()
rs[3]["trial"]["seed"] = rs[4]["trial"]["seed"]
a = agg(rs)
check(not a["scored"] and any("twice" in p or "duplicate" in p for p in a["problems"]), "item 4: two trials of one cell with the same seed in one build: UNSCORED")
a = agg(matrix_results(), "kill")
check(not a["scored"] and any("--expect" in p for p in a["problems"]), "item 4: --scored with a forced --expect cannot be scored")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "bounded" and r_["cell"] == "control" and r_["run_id"].endswith("003"):
        r_["result"] = "FAIL"
a = agg(rs)
check(a["scored"] and not a["pass"], "item 4: a complete matrix with one bounded failure is SCORED and FAILS")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] in ("kill", "hang", "flood") and r_["run_id"].endswith("003"):
        r_["result"] = "FAIL"
a = agg(rs)
check(a["scored"] and a["pass"], "item 4: shared-build failures are published as observed and do not fail the aggregate")
rs = matrix_results()
rs[0]["void"] = True
rs[0]["result"] = "VOID"
a = agg(rs)
check(not a["scored"], "item 4: a voided trial does not count toward the required 10 control trials")
rs.append(fake("bounded", "control", 50, seed=101))       # the rerun uses the voided trial's seed
a = agg(rs)
check(a["scored"], "item 4: a rerun in place of the voided trial completes the cell")

# ---- Q5 item 2: a scored row needs a verified manifest, the spec's schedule and no repeat flag
rs = matrix_results(manifest=False)
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] == "kill" and r_["run_id"].endswith("003"):
        r_["result"] = "FAIL"                                  # the reviewer's case: a manifestless matrix with a failed shared row
a = agg(rs)
check(not a["scored"] and not a["pass"] and any("verified manifest" in p for p in a["problems"]),
      "Q5 item 2: a manifestless matrix with a failed shared row is UNSCORED and gets no scored PASS")
rs = matrix_results()
rs[5]["manifest_verified"] = False
a = agg(rs)
check(not a["scored"] and any("verified manifest" in p for p in a["problems"]), "Q5 item 2: ONE row whose manifest did not verify makes the matrix UNSCORED")
a = agg(matrix_results(scored="0"))
check(not a["scored"] and any("scored=1" in p for p in a["problems"]), "Q5 item 2: manifests that do not say scored=1: UNSCORED")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] == "hang" and r_["run_id"].endswith("004"):
        r_["repeat_flag"] = True
        r_["result"] = "FAIL"                                  # a shared repeat run that fails individually must not count toward a scored PASS
a = agg(rs)
check(not a["scored"] and any("--repeat" in p for p in a["problems"]), "Q5 item D: a repeat run is rejected at eligibility (UNSCORED)")
a = agg(matrix_results(mplan="file.plan"))
check(not a["scored"] and any("built-in plan" in p for p in a["problems"]), "Q5 item 2: a manifest whose plan is not the built-in one: UNSCORED")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "bounded" and r_["cell"] == "kill":
        r_["manifest"]["phase"] = "descent"                     # the old runner: every kill at descent
a = agg(rs)
check(not a["scored"] and any("per phase" in p for p in a["problems"]), "Q5 item 2: kills all in one phase (the old runner) are not the schedule: UNSCORED")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] == "hang":
        r_["manifest"]["phase"] = "lift"
a = agg(rs)
check(not a["scored"] and any("rotation" in p for p in a["problems"]), "Q5 item 2: hangs not in rotation: UNSCORED")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "bounded" and r_["cell"] == "flood" and r_["run_id"].endswith("002"):
        r_["flood_start_in_window"] = False
a = agg(rs)
check(not a["scored"] and any("2 s and 8 s" in p for p in a["problems"]), "Q5 item 2: a flood that did not start between 2 s and 8 s: UNSCORED")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] == "kill" and r_["run_id"].endswith("003"):
        r_["manifest"]["offset_ms"] = "999"                     # same seed and plan, a different injection
a = agg(rs)
check(not a["scored"] and any("not matched" in p and "kill" in p for p in a["problems"]), "Q5 item 2: equal seed and plan but a different phase or offset: not matched (no pairing by fingerprint alone)")

# the CLI: small synthetic rings are labelled UNSCORED and exit non-zero
small = [g.make_run("control", "R2-4-c%d" % i, seed=100 + i).write(os.path.join(D, "r2_4c%d.ring" % i)) for i in range(2)]
small += [g.make_run("kill", "R2-4-k0", seed=100).write(os.path.join(D, "r2_4k0.ring"))]
rc, j, out, err = cli(small, "--scored", "--prereg", frozen_prereg(), jname="r2_4cli.json")
check(rc == 1 and "UNSCORED" in out and "SCORED matrix" not in out.replace("UNSCORED", ""), "item 4: CLI --scored on three short synthetic rings prints UNSCORED and exits 1")
check(not j["aggregate"]["scored"] and any("synthetic" in p for p in j["aggregate"]["problems"]), "item 4: the JSON says why (synthetic, short, builds)")
rc, j, out, err = cli(small, "--scored", "--prereg", frozen_prereg(), "--expect", "control", jname="r2_4cli2.json")
check(rc == 1 and "UNSCORED" in out, "item 4: CLI --scored with --expect control is UNSCORED")
rc, j, out, err = cli(small, jname="r2_4cli3.json")
check("UNSCORED" in out and j["aggregate"]["scored"] is False, "item 4: without --scored the multi-ring run is labelled UNSCORED, exploratory")

# ---------------------------------------------------------------- item 8: flood onset and exposure window
fl = (1900, 990, 20000)
rc, j, out, _ = score(g.make_run("flood", "R2-8ok", flood=fl), "r2_8ok", "flood")
check(j["result"] == "PASS" and line_ok(j, "flood onset") and line_ok(j, "flood exposure window"),
      "item 8 control: a flood ring with an observed onset and a window inside the trial passes")

r = g.make_run("flood", "R2-8a", flood=fl)
r.recs = [x for x in r.recs if not (x["kind"] == 1 and x["id"] == g.EV_FAULT_OBS)]       # only the faultctl request is left
rc, j, out, _ = score(r, "r2_8a", "flood")
check(j["result"] == "FAIL", "item 8: a flood ring with only the REQUEST event (no observed onset): FAIL")
check(not line_ok(j, "flood onset"), "item 8: ...on the flood-onset line (a request is not an observation)")

r = g.make_run("flood", "R2-8b", flood=fl)
for x in r.recs:
    if x["kind"] == 1 and x["id"] == g.EV_FAULT_OBS:
        x["stamp"] -= 4_000_000                                   # observed 4 ms BEFORE the request that is supposed to cause it
rc, j, out, _ = score(r, "r2_8b", "flood")
check(j["result"] == "FAIL" and not line_ok(j, "flood onset"), "item 8: onset observed before the request: FAIL")

r = g.make_run("flood", "R2-8c", flood=fl)
r.total = 1500                                                    # the trial is 7.5 s, the claimed window 20 s
r.recs = [x for x in r.recs if not ((x["kind"] == 0 and x["id"] >= 1500) or (x["kind"] == 3 and x["apply"] >= 1500))]
rc, j, out, _ = score(r, "r2_8c", "flood")
check(j["result"] == "FAIL" and not line_ok(j, "flood exposure window"), "item 8: a 20 s window claimed inside a 7.5 s trial: FAIL")

r = g.make_run("flood", "R2-8d", flood=(1900, 990, 20000))
r.recs = [x for x in r.recs if not ((x["kind"] == 0 and x["id"] >= 2500) or (x["kind"] == 3 and x["apply"] >= 2500))]
rc, j, out, _ = score(r, "r2_8d", "flood")
check(j["result"] == "FAIL" and not line_ok(j, "flood exposure window"), "item 8: the header trial is long enough but the recorded commits stop before the window ends: FAIL")

sys.exit(finish("Checker-R2"))
