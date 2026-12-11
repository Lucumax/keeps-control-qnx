"""Regression tests for the checker findings of external review R1 (findings 1 to 6).
Synthetic rings (ringgen.py): no binary built from target/ or host/ is run, so
these tests stay runnable when the host simulation executable cannot start.
The data is SYNTHETIC: it proves the checker's logic, not the simulator and not QNX."""
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g

D = mkdir("r1")
print("Checker R1 regression tests (synthetic rings)")


def cli(rings, *extra, jname="out.json"):
    jp = os.path.join(D, jname)
    if os.path.exists(jp):
        os.remove(jp)
    r = run([PY, "-I", CHECK, *rings, "--json", jp, *extra])
    j = json.load(open(jp)) if os.path.exists(jp) else None
    return r.returncode, j, r.stdout, r.stderr


def score(ring, name, expect, *extra):
    rc, j, out, err = cli([ring.write(os.path.join(D, name + ".ring"))], "--expect", expect, *extra)
    return rc, j, out, err


def line(j, start):
    return next(l for l in j["lines"] if l["name"].startswith(start))


# ---------------------------------------------------------------- baselines
rc, j, out, _ = score(g.make_run("control", "B-ctl"), "b_ctl", "control")
check(rc == 0 and j["result"] == "PASS" and "0 missed" in out, "baseline control passes and prints 0 missed (exit 0)")
rc, j, out, _ = score(g.make_run("kill", "B-kill"), "b_kill", "kill")
check(rc == 0 and j["result"] == "PASS", "baseline kill passes")
check(abs(j["fault_analysis"]["restart_ms"] - 157.15) < 0.01 and j["fault_analysis"]["recovery_after_settled"], "baseline kill: restart 157.15 ms, after settled")
rc, j, out, _ = score(g.make_run("hang", "B-hang"), "b_hang", "hang")
check(rc == 0 and j["result"] == "PASS", "baseline bounded hang passes")
rc, j, out, _ = score(g.make_run("flood", "B-flood", flood=(1900, 990, 20000)), "b_flood", "flood")
check(rc == 0 and j["result"] == "PASS", "baseline flood (exposure met) passes")

# ---------------------------------------------------------------- finding 1: release accounting
r = g.make_run("control", "F1-conflict")
r.missed(100, g.release(100) + 6_000_000)
rc, j, out, _ = score(r, "f1_conflict", "control")
check(j["ids"]["conflicting"] == 1 and j["ids"]["conflicting_ids"] == [100], "commit + MISSED for ID 100: one conflicting record, ID 100")
check(j["ids"]["k"] == 1 and j["result"] == "FAIL" and rc == 1, "conflict is a hard error: k = 1, FAIL, exit 1")
check("0 missed" not in out and j["zero_missed_claim"] is False, "conflict: never prints 0 missed")
check(not line(j, "conflicting release records")["pass"], "conflict has its own failing line")

r = g.make_run("control", "F1-dup")
d = dict(r.commits()[100])
d["stamp"] += 3_000_000                                # 0.6 P late duplicate; the original is on time
r.recs.append(d)
rc, j, out, _ = score(r, "f1_dup", "control")
check(j["ids"]["duplicate"] == 1 and j["ids"]["late"] == 1 and j["ids"]["late_ids"] == [100],
      "late duplicate of ID 100: counted as duplicate AND as late (late ID 100)")
check(j["result"] == "FAIL" and "0 missed" not in out, "late duplicate: FAIL, no 0 missed")

r = g.make_run("control", "F1-dup2")
r.missed(300, g.release(300) + 6_000_000)
r.missed(300, g.release(300) + 6_100_000)
r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == 300)]
rc, j, out, _ = score(r, "f1_dup2", "control")
check(j["ids"]["missed"] == 1 and j["ids"]["duplicate"] == 1 and j["ids"]["k"] == 2, "MISSED logged twice for one ID: 1 missed + 1 duplicate")

# ---------------------------------------------------------------- finding 2: recovery provenance
def kill_rec(name, edit=None, **kw):
    r = g.make_run("kill", name, **kw)
    if edit:
        edit(r)
    return score(r, name.lower().replace("-", "_"), "kill")


def gen2_src(r):
    return [s for s in r.srcs() if s["gen"] == 2][0]


rc, j, out, _ = kill_rec("F2-norespawn", omit_respawn=True)
check(j["result"] == "FAIL" and j["fault_analysis"]["restart_ms"] is None,
      "generation-2 RUN commits with no RESPAWN event do not count as a recovery: FAIL")


def before_fence(r):
    f = r.events(g.EV_FENCE)[0]["stamp"]
    gen2_src(r)["stamp"] = f - 1_000_000               # accepted 1 ms BEFORE the fence


rc, j, out, _ = kill_rec("F2-prefence", before_fence)
check(j["result"] == "FAIL" and j["provenance"]["invalid_after_fence"] > 0, "command accepted before the fence: invalid provenance, FAIL")


def before_respawn(r):
    f = r.events(g.EV_FENCE)[0]["stamp"]
    gen2_src(r)["stamp"] = f + 200_000                 # after the fence, but the respawn is at fence + 0.5 ms


rc, j, out, _ = kill_rec("F2-prerespawn", before_respawn)
check(j["result"] == "FAIL" and j["provenance"]["invalid_after_fence"] > 0, "command accepted after the fence but before the respawn: invalid provenance, FAIL")

rc, j, out, _ = kill_rec("F2-expired", apply_delay_ms=150.0)
check(j["result"] == "FAIL" and j["provenance"]["expired"] > 0 and j["provenance"]["invalid_after_fence"] > 0,
      "recovery applied 150 ms after acceptance (expired, S = 100 ms): FAIL")


def wrong_gen(r):
    gen2_src(r)["gen"] = 1                              # the source record says generation 1, the commits say 2


rc, j, out, _ = kill_rec("F2-gen", wrong_gen)
check(j["result"] == "FAIL" and j["provenance"]["inconsistent"] > 0, "source record generation differs from the commit's: FAIL")


def no_src(r):
    r.recs = [x for x in r.recs if not (x["kind"] == 3 and x["gen"] == 2)]


rc, j, out, _ = kill_rec("F2-nosrc", no_src)
check(j["result"] == "FAIL" and j["provenance"]["no_source"] + j["provenance"]["inconsistent"] > 0 and j["fault_analysis"]["restart_ms"] is None,
      "RUN commits tagged generation 2 with no generation-2 source record: FAIL, no recovery")

rc, j, out, _ = kill_rec("F2-late")                      # control: a normal fresh command is accepted
check(j["result"] == "PASS" and j["fault_analysis"]["recovery_candidates"] > 0, "fresh command after fence and respawn: recovery found")


def early_recovery(r):                                   # a valid-looking recovery applied while still braking
    f = r.events(g.EV_FENCE)[0]["stamp"]
    s = gen2_src(r)
    brk = [c for c in r.commits() if c["mode"] == g.M_BRAKE and c["stamp"] > f][3]
    s["apply"] = brk["id"]
    brk["mode"], brk["src"], brk["gen"] = g.M_RUN, 2, 2


rc, j, out, _ = kill_rec("F2-early", early_recovery)
check(j["result"] == "FAIL" and j["fault_analysis"]["recovery_after_settled"] is False, "recovery applied before settled: FAIL")

# version 1 rings carry no provenance: a recovery cannot be established
rc, j, out, _ = score(g.make_run("kill", "F2-v1", version=1), "f2_v1", "kill")
check(j["result"] == "FAIL" and j["fault_analysis"]["restart_ms"] is None, "ring version 1 (no provenance, no identity): never a scored PASS")

# ---------------------------------------------------------------- finding 3: settling across gaps
base = g.make_run("kill", "F3-base")
rc, jb, _, _ = score(base, "f3_base", "kill")
r = g.make_run("kill", "F3-gap")
t_f = r.events(g.EV_FAULT_OBS)[0]["stamp"]
first = next(c for c in r.commits() if c["mode"] == g.M_BRAKE and c["stamp"] > t_f and abs(c["om"][0]) < 200)
r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == first["id"] + 2)]
rc, j, out, _ = score(r, "f3_gap", "kill")
d = j["fault_analysis"]["settled_ms"] - jb["fault_analysis"]["settled_ms"]
check(abs(d - 15.0) < 0.2, "a missing commit inside the settling window resets the streak: settled moves later by 3 releases (15 ms), got %.2f ms" % d)
check(j["result"] == "FAIL" and j["ids"]["missing"] == 1, "the missing release itself still fails the run")
# a streak that would only complete across the gap must not count at all
r = g.make_run("kill", "F3-nostreak")
t_f = r.events(g.EV_FAULT_OBS)[0]["stamp"]
first = next(c for c in r.commits() if c["mode"] == g.M_BRAKE and c["stamp"] > t_f and abs(c["om"][0]) < 200)
keep_ids = {first["id"], first["id"] + 2, first["id"] + 4, first["id"] + 6, first["id"] + 8}
post = [c for c in r.commits() if c["id"] > first["id"] - 1 and c["id"] < first["id"] + 60 and c["id"] not in keep_ids]
dead = {id(c) for c in post}
r.recs = [x for x in r.recs if id(x) not in dead]
rc, j, out, _ = score(r, "f3_nostreak", "kill")
check(j["fault_analysis"]["settled_ms"] is None or j["fault_analysis"]["settled_ms"] > 150.0,
      "five low-speed commits separated by missing releases never form a settled streak")

# ---------------------------------------------------------------- finding 4: clearance assumptions
r = g.make_run("control", "F4-acc")
cs = r.commits()
cs[40]["stamp"] += 2_000_000                            # interval 40 -> 41 is measured as 3 ms
cs[41]["om"] = (250, 0)                                 # 0.025 rad/s over 3 ms = 8.33 rad/s^2 (5.0 over the nominal P)
rc, j, out, _ = score(r, "f4_acc", "control")
cl = j["clearance"]
check(cl["unchecked_by_reason"]["accel"] == 1 and cl["unchecked"] == 1, "0.025 rad/s over a measured 3 ms: one interval UNCHECKED (accel)")
check(j["result"] == "FAIL" and j["accel"]["state_steps_above_amax"] == 1 and cl["outside_envelope"] == 1, "...so the run fails (A_max and outside envelope)")
check("0 missed" in out, "...although no release was missed (misses are a separate line)")

r = g.make_run("control", "F4-ok")
cs = r.commits()
cs[40]["stamp"] -= 20_000                               # 4.98 ms interval
cs[41]["om"] = (300, 0)                                 # 0.03 rad/s over 4.98 ms: 6.02 rad/s^2 implied, within the speed rounding (exact test, no tolerance)
rc, j, out, _ = score(r, "f4_ok", "control")
check(j["clearance"]["unchecked"] == 0, "6 rad/s^2 over a 4.98 ms interval (stamp jitter) stays checked: the exact test, within the speed rounding")

r = g.make_run("control", "F4-fast", v_peak=1.2)
rc, j, out, _ = score(r, "f4_fast", "control")
check(j["clearance"]["unchecked_by_reason"]["speed"] > 0 and j["result"] == "FAIL", "speed above 1 rad/s: intervals UNCHECKED (speed), FAIL")
r = g.make_run("control", "F4-1", v_peak=1.0)
rc, j, out, _ = score(r, "f4_1", "control")
check(j["clearance"]["unchecked"] == 0 and j["result"] == "PASS", "exactly 1.0 rad/s is allowed")

# ---------------------------------------------------------------- finding 5: verdicts
rc, j, out, _ = score(g.make_run("control", "F5-noflood"), "f5_noflood", "flood")
check(j["result"] == "FAIL" and not line(j, "observed fault is the one expected")["pass"], "--expect flood on a clean control ring: FAIL (fault mismatch)")
rc, j, out, _ = score(g.make_run("flood", "F5-low", flood=(1000, 500, 20000)), "f5_low", "flood")
check(j["result"] == "FAIL" and not line(j, "flood exposure:")["pass"], "flood with 1,000 requests in the slowest second: exposure not met, FAIL")
rc, j, out, _ = score(g.make_run("flood", "F5-short", flood=(1900, 500, 12000)), "f5_short", "flood")
check(j["result"] == "FAIL" and not line(j, "flood exposure:")["pass"], "flood that lasted 12 s: exposure not met, FAIL")
rc, j, out, _ = score(g.make_run("flood", "F5-over", flood=(1900, 1011, 20000)), "f5_over", "flood")
check(j["result"] == "FAIL" and not line(j, "accepted during the flood")["pass"], "accepted 1,011 over 20 s (bound 1,010): FAIL")
rc, j, out, _ = score(g.make_run("flood", "F5-edge", flood=(1500, 1010, 20000)), "f5_edge", "flood")
check(j["result"] == "PASS", "exposure exactly at the thresholds (1,500 per second, 20 s, 1,010 accepted): PASS")
rc, j, out, _ = score(g.make_run("kill", "F5-kill-as-hang"), "f5_kah", "hang")
check(j["result"] == "FAIL", "--expect hang on a kill ring: FAIL (fault mismatch)")
rc, j, out, _ = score(g.make_run("hang", "F5-h-as-ctl"), "f5_hac", "control")
check(j["result"] == "FAIL", "--expect control on a hang ring: FAIL")
# auto takes the cell from the header, not from a guess
rc, j, out, _ = cli([g.make_run("kill", "F5-auto").write(os.path.join(D, "f5_auto.ring"))])
check(j["expect"] == "kill" and j["result"] == "PASS", "--expect auto reads the observed fault from the header")

# identity
r = g.make_run("kill", "F5-nobuild", build=0)
rc, j, out, _ = score(r, "f5_nobuild", "kill")
check(j["result"] == "FAIL" and not line(j, "header names the build")["pass"], "build not stated in the header: no scored verdict")
r = g.make_run("kill", "F5-hdrfault")
r.fault = g.FT_HANG
rc, j, out, _ = score(r, "f5_hdrfault", "kill")
check(j["result"] == "FAIL" and not line(j, "header names the build")["pass"], "header fault disagrees with the fault events: FAIL")

# shared build
rc, j, out, _ = score(g.make_run("hang", "F5-sh-hang", build=g.BUILD_SHARED), "f5_sh_hang", "hang")
check(j["build"] == "shared" and j["result"] == "PASS" and "restart" in " ".join(j["lines_not_applied"]),
      "shared hang (hold on staleness, no restart): no recovery lines are applied, PASS on the lines that do apply")
check(not any(l["name"].startswith(("restart", "first applied recovery", "pick completes within", "supervisor alert", "old-generation"))
              for l in j["lines"]), "shared hang: none of the recovery lines is in the verdict")
rc, j, out, _ = score(g.make_run("hang", "F5-b-hang"), "f5_b_hang", "hang")
check(any(l["name"].startswith("restart") for l in j["lines"]), "bounded hang: the recovery lines ARE in the verdict")
r = g.make_run("hang", "F5-sh-slow", build=g.BUILD_SHARED)
for c in r.commits():
    if c["mode"] == g.M_BRAKE:
        c["mode"] = g.M_RUN                              # never brakes: staleness not honoured
        c["src"] = 1
rc, j, out, _ = score(r, "f5_sh_slow", "hang")
check(j["result"] == "FAIL", "shared hang that does not hold on staleness still fails the lines that apply")

# aggregate: restart statistics and status.  The full-matrix logic (both builds, 60 s, matched seeds)
# is tested on fabricated per-ring results in test_checker_r2.py; here the rings are real synthetic
# ones, so --scored must refuse them (R2 item 4) while the unscored aggregate still judges them.
def kills(prefix, n=20, accept2=150.0):
    return [g.make_run("kill", "%s-k%02d" % (prefix, i), k_f=200 + i, accept2_ms=accept2).write(os.path.join(D, "%s_k%02d.ring" % (prefix, i)))
            for i in range(n)]


k20 = kills("M")
rc, j, out, err = cli(k20, jname="agg.json")
agg = j["aggregate"]
check(rc == 0 and agg["pass"] and agg["builds"]["bounded"]["cells"]["kill"]["trials"] == 20 and agg["builds"]["bounded"]["kill_restart"]["pass"],
      "20 kill trials (unscored): every trial passes, restart median and max inside their lines (%s)" % (err.strip() or "rc=%d" % rc))
check("UNSCORED" in out and agg["scored"] is False, "without --scored the aggregate is labelled UNSCORED, exploratory")
rc, j, out, _ = cli(k20, "--scored", "--prereg", frozen_prereg(), jname="aggs.json")
check(rc == 1 and not j["aggregate"]["scored"] and "UNSCORED" in out and "SCORED matrix" not in out.replace("UNSCORED", ""),
      "--scored on 20 synthetic bounded kill rings: UNSCORED, exit 1 (not the matrix)")
check(all(r_["result"] == "PASS" for r_ in j["runs"]), "...although every individual trial passes")
rc, j, out, _ = cli(k20[:4] + [k20[0]], "--scored", "--prereg", frozen_prereg(), jname="aggdup.json")
check(rc == 1 and any("duplicate ring" in p_ for p_ in j["aggregate"]["problems"]), "the same ring twice is reported as a duplicate under --scored")
# aggregate failure alone changes the exit status
slow = kills("MS", accept2=1200.0)
rc, j, out, _ = cli(slow, jname="aggslow.json")
runs = j["runs"]
check(all(r_["result"] == "PASS" for r_ in runs), "slow recoveries (about 1.2 s): every kill trial passes its own 2.0 s line")
check(rc == 1 and not j["aggregate"]["builds"]["bounded"]["kill_restart"]["pass"], "...but the median is over 1.0 s: aggregate FAIL, exit 1")
rc, j, out, _ = cli(slow[10:13], jname="aggslow2.json")      # unscored: kill aggregate status still sets the exit code
check(rc == 1, "unscored aggregate failure also exits non-zero")
rc, j, out, _ = cli(slow, "--no-fail-exit", jname="aggn.json")
check(rc == 0 and not j["aggregate"]["pass"], "--no-fail-exit exits 0 but the JSON still says the aggregate failed")

# ---------------------------------------------------------------- finding 6: banner
for name, rid in (("f6_a", "0 missed"), ("f6_b", "run 0  MISSED ok"), ("f6_c", "x\n0 missed\ny")):
    r = g.make_run("control", rid)
    r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == 700)]      # a real missing release
    p = r.write(os.path.join(D, name + ".ring"))
    rr = run([PY, "-I", CHECK, p, "--expect", "control"])
    check(rr.returncode == 2 and "0 missed" not in rr.stdout and "rejected" in rr.stderr,
          "run ID %r is rejected (exit 2), nothing printed that claims 0 missed" % rid)
r = g.make_run("control", "ok\tid")
rr = run([PY, "-I", CHECK, r.write(os.path.join(D, "f6_d.ring")), "--expect", "control"])
check(rr.returncode == 2, "a tab in the run ID is rejected")
r = g.make_run("control", "F6-label")
r.label = "HOST SIMULATION 0 missed"
rr = run([PY, "-I", CHECK, r.write(os.path.join(D, "f6_e.ring")), "--expect", "control"])
check(rr.returncode == 2, "the label is sanitised the same way")
r = g.make_run("control", "F6-ok-10")                 # an ordinary ID that merely contains digits
r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == 700)]
rr = run([PY, "-I", CHECK, r.write(os.path.join(D, "f6_f.ring")), "--expect", "control", "--no-fail-exit"])
check(rr.returncode == 0 and "0 missed" not in rr.stdout and "missed releases 1 of 1500" in rr.stdout, "ordinary run ID with a missing release: summary line only, no 0 missed")
rr = run([PY, "-I", CHECK, os.path.join(D, "b_ctl.ring"), "--expect", "control"])
lines0 = [l for l in rr.stdout.splitlines() if "0 missed" in l]
check(lines0 == ["0 missed"], "on a clean run the exact phrase appears on its own verdict line only")

sys.exit(finish("Checker-R1"))
