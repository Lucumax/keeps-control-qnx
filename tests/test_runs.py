"""Control, kill, hang, flood and freeze runs through the host simulation,
scored by the independent checker against the SPEC section 7 pass lines.
HOST SIMULATION: not QNX, not timing evidence."""
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

d = mkdir("runs")
print("Scored runs (HOST SIMULATION)")


def go(name, *args, expect="auto", dur="25"):
    ring = os.path.join(d, name + ".ring")
    stats = os.path.join(d, name + ".stats.json")
    hostsim(HOSTSIM, ring, "--stats", stats, "--duration", dur, "--run-id", "T-" + name, *args)
    j, out = checker(ring, os.path.join(d, name + ".json"), "--expect", expect)
    return j, out, json.load(open(stats)), ring


# control
j, out, st, _ = go("control", "--fault", "none", expect="control", dur="15")
check(j["result"] == "PASS", "control run passes every line")
check(j["ids"]["k"] == 0 and j["ids"]["late"] == 0 and "0 missed" in out, "control: 0 missed, 0 late")
check(j["pick_complete_s"] is not None, "control: the pick completes")
check("HOST SIMULATION" in j["file_label"], "control: ring header carries the HOST SIMULATION label")
check(j["ring_version"] == 2 and j["build"] == "bounded" and j["header_fault"] == "none", "control: ring version 2, header says bounded build, no fault")
check(j["provenance"]["run_commits"] > 0 and j["provenance"]["no_source"] == 0 and j["provenance"]["expired"] == 0
      and j["provenance"]["duplicate_src"] == 0 and j["provenance"]["inconsistent"] == 0,
      "control: every RUN commit names its source command (same generation), none expired, no duplicate SRC")
check(j["trial"] is not None and j["trial"]["seed"] == 1 and j["duration_s"] == 15.0,
      "control: the ring records its trial (seed 1) and length (15 s)")
# the run ID is printed in the checker banner: the simulator refuses one that spoofs the verdict phrase
rr = run([HOSTSIM, "--out", os.path.join(d, "bad.ring"), "--duration", "1", "--run-id", "0 missed"])
check(rr.returncode == 2 and not os.path.exists(os.path.join(d, "bad.ring")), "hostsim rejects --run-id '0 missed' (exit 2, no ring written)")
rr = run([HOSTSIM, "--out", os.path.join(d, "bad2.ring"), "--duration", "1", "--run-id", "a\tb"])
check(rr.returncode == 2, "hostsim rejects a run ID with a control character")

# kill in each motion phase
restarts = []
rings = []
for ph, off in (("approach", 700), ("descent", 500), ("lift", 400), ("carry", 300)):
    j, out, st, ring = go("kill_" + ph, "--fault", "kill", "--fault-phase", ph, "--fault-offset-ms", str(off), "--seed", "3")
    rings.append(ring)
    fa = j["fault_analysis"]
    check(not j.get("void"), "kill/%s: not void (arm speed at t_f %.2f rad/s)" % (ph, fa["arm_speed_at_t_f"]))
    check(j["result"] == "PASS", "kill/%s: every pass line holds" % ph)
    check(j["ids"]["k"] == 0 and j["ids"]["late"] == 0 and "0 missed" in out, "kill/%s: 0 missed, 0 late" % ph)
    check(fa["braking_begins_ms"] <= 105.0, "kill/%s: braking begins within S + P (%.1f ms)" % (ph, fa["braking_begins_ms"]))
    check(fa["settled_ms"] <= 400.0, "kill/%s: settled within 400 ms (%.1f ms)" % (ph, fa["settled_ms"]))
    check(fa["old_generation_applied_after_fence"] == 0, "kill/%s: 0 old-generation commands applied after the fence" % ph)
    check(fa["recovery_after_settled"], "kill/%s: first applied recovery after settled" % ph)
    check(st["straggler_old_generation_rejected"] == 1 and st["envelope"]["rejects"]["STALE_GEN"] >= 1,
          "kill/%s: the in-flight old-generation command is rejected STALE_GEN" % ph)
    check(st["planner"]["final_generation"] == 2, "kill/%s: generation 2 after one kill" % ph)
    check(j["header_fault"] == "kill" and j["build"] == "bounded", "kill/%s: header names the observed fault and the build" % ph)
    check(j["provenance"]["invalid_after_fence"] == 0 and j["provenance"]["expired"] == 0 and j["provenance"]["no_source"] == 0,
          "kill/%s: every command applied after the fence is generation 2, accepted after the fence and the respawn, not expired" % ph)
    check(st["envelope"]["rejects"]["NOT_HELD"] >= 1,
          "kill/%s: the first fresh command arrives while the arm is braking and is refused NOT_HELD until the held pose is known (%d)" % (ph, st["envelope"]["rejects"]["NOT_HELD"]))
    restarts.append(fa["restart_ms"])
print("  kill restart times (ms): %s" % ", ".join("%.1f" % r for r in restarts))
r = run([PY, "-I", CHECK, *rings, "--no-fail-exit"])
check("kill aggregate" in r.stdout and '"pass": true' in r.stdout and "UNSCORED" in r.stdout,
      "four kills: the restart statistics pass, labelled UNSCORED (exploratory)")
r = run([PY, "-I", CHECK, *rings, "--scored", "--prereg", frozen_prereg()])
check(r.returncode == 1 and "UNSCORED" in r.stdout and "SCORED matrix" not in r.stdout.replace("UNSCORED", ""),
      "four kills against the 20-kill matrix: --scored prints UNSCORED and exits non-zero")

# hang in each phase
for ph, off in (("approach", 700), ("descent", 500), ("lift", 400), ("carry", 300)):
    j, out, st, _ = go("hang_" + ph, "--fault", "hang", "--fault-phase", ph, "--fault-offset-ms", str(off), "--seed", "5")
    fa = j["fault_analysis"]
    check(not j.get("void"), "hang/%s: not void" % ph)
    check(j["result"] == "PASS", "hang/%s: every pass line holds" % ph)
    check(j["ids"]["k"] == 0 and j["ids"]["late"] == 0 and "0 missed" in out, "hang/%s: 0 missed, 0 late" % ph)
    check(240.0 <= fa["t_f_to_fence_ms"] <= 260.0, "hang/%s: t_f to timeout (T_hb) %.1f ms reported" % (ph, fa["t_f_to_fence_ms"]))
    check(fa["old_generation_applied_after_fence"] == 0, "hang/%s: 0 old-generation commands applied" % ph)

# flood
j, out, st, _ = go("flood", "--fault", "flood", "--fault-at", "3", "--flood-s", "20", "--duration", "30", "--seed", "7")
fl = st["flood"]
check(j["result"] == "PASS" and j["ids"]["k"] == 0 and j["ids"]["late"] == 0, "flood: 0 missed, 0 late, all lines")
check(fl["invalid_accepted"] == 0, "flood: 0 invalid commands applied")
check(fl["accepted_during_flood"] <= fl["accepted_bound"], "flood: accepted %d within bucket bound %d" % (fl["accepted_during_flood"], fl["accepted_bound"]))
check(fl["min_received_per_second"] >= 1500, "flood: exposure met (%d requests in the slowest second)" % fl["min_received_per_second"])
ev = {e["event"]: e["s"] for e in j["events"]}
check("FAULT_REQ" in ev and "FAULT_OBS" in ev and ev["FAULT_OBS"] >= ev["FAULT_REQ"],
      "flood: the onset is a FAULT_OBS event (first flood request received), at or after the FAULT_REQ event")
check(all(l["pass"] for l in j["lines"] if l["name"].startswith(("flood onset", "flood exposure window"))) and
      any(l["name"].startswith("flood exposure window") for l in j["lines"]),
      "flood: the onset is observed and the exposure window lies inside the recorded trial")
check(j["trial"] is not None and j["trial"]["seed"] == 7 and "%016x" % j["trial"]["plan"] == st["plan_fingerprint"],
      "flood: the TRIAL event carries the seed and the plan fingerprint the stats file reports")
check(j["flood"]["min_received_per_second"] == fl["min_received_per_second"] and j["flood"]["duration_s"] >= 20.0
      and j["flood"]["accepted_during_flood"] == fl["accepted_during_flood"],
      "flood: the ring header carries the exposure the checker scores (min per second, duration, accepted)")
jc, outc, stc, _ = go("flood_ctl_as_flood", "--fault", "none", dur="15", expect="flood")
check(jc["result"] == "FAIL", "a control run scored with --expect flood: FAIL (no exposure, fault mismatch)")
check(st["envelope"]["rejects"]["BUCKET"] > 0, "flood: the token bucket rejected requests")

# frozen writer
j, out, st, _ = go("freeze", "--fault", "freeze", "--fault-at", "2.3", "--duration", "10", "--seed", "9")
fa = j["fault_analysis"]
check(not j.get("void") and j["result"] == "PASS", "freeze: passes (braking and settling lines), not void")
check(j["ids"]["k"] == 0 and j["ids"]["late"] == 0, "freeze: 0 missed, 0 late")
check(st["mailbox"]["expired"] > 0, "freeze: the setpoint expired into hold")

sys.exit(finish("Runs"))
