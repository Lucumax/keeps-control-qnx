"""Q6 checker changes (items 1 and 2, flood item 12): one period, the target flag, the schedule's own offsets, measured flood exposure
in both builds, the offset-VOID rule, the runner's journal, and the window / whole-trial accepted counts.  Fabricated per-ring results
(as in test_checker_r2.py) and synthetic rings: this proves the checker's logic, not the simulator and not QNX."""
import hashlib
import importlib.util
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g
import test_checker_r2_lib as r2

D = mkdir("q6")
print("Checker Q6 regression tests")
ck = r2.ck
agg, matrix_results, fake = r2.agg, r2.matrix_results, r2.fake

a = agg(matrix_results())
check(a["scored"] and a["pass"] and not a["problems"], "positive control: the full matrix on the schedule's seeds and offsets is SCORED")

# item 1: the reviewer's case, bounded at 5 ms and shared at 20 ms, otherwise perfect rows
rs = matrix_results()
for r_ in rs:
    r_["period_ms"] = 5.0 if r_["build"] == "bounded" else 20.0
    r_["manifest"]["period_ms"] = "5" if r_["build"] == "bounded" else "20"
a = agg(rs)
check(not a["scored"] and any("one period" in p or "share one period" in p for p in a["problems"]), "Q6 item 1: bounded at 5 ms and shared at 20 ms must not score")
a = agg(matrix_results(target=False))
check(not a["scored"] and any("target flag" in p for p in a["problems"]), "Q6 item 1: rows without the target flag are not scored")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "bounded" and r_["cell"] == "kill" and r_["run_id"].endswith("003"):
        r_["manifest"]["offset_ms"] = "301.0" if r_["manifest"]["offset_ms"] != "301.0" else "302.0"        # an arbitrary offset, equal in the ring and the manifest
a = agg(rs)
check(not a["scored"] and any("not the schedule's own" in p for p in a["problems"]), "Q6 item 1: an offset that is not the schedule's for that seed: UNSCORED")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "shared" and r_["cell"] == "flood" and r_["run_id"].endswith("004"):
        r_["flood_exposure_met"] = False                        # a shared flood that did not receive 1,500 per second over 20 s, as a result PASS
a = agg(rs)
check(not a["scored"] and any("exposure" in p and "shared" in p for p in a["problems"]), "Q6 item 1: a shared flood below the measured exposure does not count")
rs = matrix_results()
for r_ in rs:
    if r_["build"] == "bounded" and r_["cell"] == "control" and r_["run_id"].endswith("002"):
        r_["manifest"]["seed"] = "999"
        r_["trial"]["seed"] = 999
a = agg(rs)
check(not a["scored"] and any("seeds that are not the schedule's" in p for p in a["problems"]), "Q6 item 1: a seed outside the schedule's range: UNSCORED")
a = ck.aggregate(matrix_results(), True, "auto", None, 10)
check(not a["scored"] and any("no journal" in p for p in a["problems"]), "Q6 item 2: a scored request with no journal is UNSCORED, whatever the rows say")

# item 1: the offset rule is a VOID, by a rule that does not look at the outcome
MF = os.path.join(D, "trial.kcm")
MTEXT = "kcm 1\nrun_id=Q6-M\nbuild=bounded\nperiod_ms=5\nduration_s=7.5\nseed=207\nplan=builtin\nfault=kill\nphase=descent\noffset_ms=400\nscored=1\n"
open(MF, "w", newline="").write(MTEXT)


def mring(name, off):
    r = g.make_run("kill", name, target=True, seed=207)
    g.add_manifest(r, MF, phase="descent", offset_ms=off)
    return r


def cli(ring, name, *extra):
    p = ring.write(os.path.join(D, name + ".ring"))
    jp = os.path.join(D, name + ".json")
    if os.path.exists(jp):
        os.remove(jp)
    r = run([PY, "-I", CHECK, p, "--json", jp, "--expect", "kill", *extra])
    return (json.load(open(jp)) if os.path.exists(jp) else None), r


j, r = cli(mring("Q6-M", 400.0), "off_ok", "--manifest", MF)
check(j["result"] == "PASS" and j["offset_in_tolerance"] is True, "Q6 item 1: an injection at the manifest's offset passes")
j, r = cli(mring("Q6-M", 445.0), "off_late", "--manifest", MF)
check(j["result"] == "VOID" and j["offset_in_tolerance"] is False and "manifest said" in j["void_reason"] and r.returncode == 3,
      "Q6 item 1: an injection 45 ms late is VOID (exit 3), by the offset rule, not a FAIL")
j, r = cli(mring("Q6-M", 350.0), "off_early", "--manifest", MF)
check(j["result"] == "VOID", "Q6 item 1: an injection 50 ms early is VOID too")

# item 12: the window and whole-trial counts are both printed
j, r = cli(g.make_run("flood", "Q6-FL", target=True, flood=(1900, 1000, 21000)), "fl", "--expect", "flood") if False else (None, None)
rf = g.make_run("flood", "Q6-FL", target=True, flood=(1900, 1000, 21000))
p = rf.write(os.path.join(D, "fl.ring"))
r = run([PY, "-I", CHECK, p, "--expect", "flood", "--no-fail-exit"])
check("whole trial" in r.stdout and "window" in r.stdout, "Q6 item 12: the flood line prints the window and whole-trial accepted counts")

# item 2 (Q6) and Q7 items 4/5: the journal
SD = os.path.join(D, "sched")
os.makedirs(SD, exist_ok=True)
run([PY, "-I", os.path.join(ROOT, "tools", "qnx", "schedule.py"), SD, "--tag", "Q"])
rows = [ln.split("\t") for ln in open(os.path.join(SD, "schedule.tsv")).read().splitlines()[1:]]
C1SLOT = [r_[0] for r_ in rows if r_[1] == "control" and r_[2] == "1"][0]
tsv_sha = hashlib.sha256(open(os.path.join(SD, "schedule.tsv"), "rb").read()).hexdigest()
meta_sha = hashlib.sha256(open(os.path.join(SD, "schedule.meta"), "rb").read()).hexdigest()
SHA = lambda rid: hashlib.sha256(rid.encode()).hexdigest()


def ok_end(rid):
    return "result=PASS ring_sha256=%s reason=" % SHA(rid)


def write_journal(path, drop=None, extra=None, mutate=None, sched_detail=None):
    recs = [("SCHEDULE", "", "", "", "", "", "", sched_detail or ("sha256=%s meta_sha256=%s" % (tsv_sha, meta_sha)))]
    for slot, cell, i, build, base, seed in rows:
        rid = "%s_a1" % base
        recs.append(("RESERVE", slot, cell, i, build, base, "1", rid, ""))
        recs.append(("START", slot, cell, i, build, base, "1", rid, ""))
        recs.append(("END", slot, cell, i, build, base, "1", rid, ok_end(rid)))
    recs = [r for r in recs if not (drop and drop(r))]
    if extra:
        recs += extra
    if mutate:
        recs = mutate(recs)
    with open(path, "w", newline="") as f:
        f.write("seq\tutc\tevent\tslot\tcell\ti\tbuild\tbase\tattempt\trun_id\tdetail\n")
        for k, r in enumerate(recs, 1):
            if r[0] == "SCHEDULE":
                f.write("%d\t2026-12-10T00:00:00Z\tSCHEDULE\t\t\t\t\t\t0\t\t%s\n" % (k, r[7]))
            else:
                f.write("%d\t2026-12-10T00:00:00Z\t%s\n" % (k, "\t".join(r[:1] + r[1:])))
    return path


def jp(**kw):
    pr_ = ck.journal_problems(write_journal(os.path.join(D, "j.tsv"), **kw), SD, [])
    return [p for p in pr_ if not p.startswith("counted attempts of the journal without a ring")]     # no rings are given here: that line is tested on its own


def A(ev, build, n, detail="", cell="control", i="1", slot=None):
    slot = slot or C1SLOT
    base = {"bounded": "Q10_c01_b", "shared": "Q10_c01_s"}[build]
    return (ev, slot, cell, i, build, base, str(n), "%s_a%d" % (base, n), detail)


check(jp() == [], "Q6 item 2: a journal of 100 reserved, started and ended first attempts shows the full schedule once each")
pr = jp(drop=lambda r: r[0] == "END" and r[2] == "kill" and r[3] == "3" and r[4] == "shared")
check(any("kill 3" in p and "no complete pair" in p for p in pr), "Q6 item 2: a trial that started and never ended is named")
pr = jp(drop=lambda r: r[2] == "flood" and r[3] == "5")
check(any("flood 5" in p and "never started" in p for p in pr) and any("completed flood pairs" in p for p in pr), "Q6 item 2: a missing trial is named and the total comes from the journal")
extra = [A("RESERVE", "bounded", 2), A("START", "bounded", 2), A("END", "bounded", 2, ok_end("Q10_c01_b_a2"))]
pr = jp(extra=extra)
check(any("run twice" in p for p in pr), "Q6 item 2: a second attempt with no reason on the first is 'run twice without a reason'")
pr = jp(mutate=lambda recs: recs[:5] + recs[6:])
check(pr != [], "Q6 item 2: a journal with a line removed is caught")
check(any(p.startswith("counted attempts of the journal without a ring") for p in ck.journal_problems(write_journal(os.path.join(D, "j2.tsv")), SD, [])),
      "Q6 item 2: counted attempts with no ring given to the checker are named")
with open(os.path.join(D, "bad.tsv"), "w") as f:
    f.write("seq\tutc\tevent\n1\tx\tSTART\n")
check(ck.journal_problems(os.path.join(D, "bad.tsv"), SD, []) != [], "Q6 item 2: a journal that does not start with SCHEDULE is rejected")

# Q7 item 5.  The first attempt of slot 1 control 1: bounded VOID (reason in the END row), shared PASS; then the pair again.
VOID1 = [A("RESERVE", "bounded", 1), A("START", "bounded", 1), A("END", "bounded", 1, "result=VOID ring_sha256=%s reason=injection outside the tolerance" % SHA("v")),
         A("RESERVE", "shared", 1), A("START", "shared", 1), A("END", "shared", 1, ok_end("Q10_c01_s_a1"))]
PAIR2 = [A("RESERVE", "bounded", 2), A("START", "bounded", 2), A("END", "bounded", 2, ok_end("Q10_c01_b_a2")),
         A("RESERVE", "shared", 2), A("START", "shared", 2), A("END", "shared", 2, ok_end("Q10_c01_s_a2"))]
is_c1 = lambda r: r[2] == "control" and r[3] == "1"
good = jp(drop=is_c1, extra=VOID1 + [A("PAIRED_RERUN", "shared", 1, "partner build was VOID")] + PAIR2)
check(good == [], "Q7 item 5: a VOID on one build, a PAIRED_RERUN on the other, then a good pair: no problem (%s)" % good[:2])
# the reviewer's case: a completed failed pair relabelled by two reciprocal PAIRED_RERUN rows
RECIP = [A("RESERVE", "bounded", 1), A("START", "bounded", 1), A("END", "bounded", 1, "result=FAIL ring_sha256=%s reason=" % SHA("b1")),
         A("RESERVE", "shared", 1), A("START", "shared", 1), A("END", "shared", 1, "result=FAIL ring_sha256=%s reason=" % SHA("s1")),
         A("PAIRED_RERUN", "bounded", 1, "partner"), A("PAIRED_RERUN", "shared", 1, "partner")]
pr = jp(drop=is_c1, extra=RECIP + PAIR2)
check(any("not justified" in p for p in pr) and any("run twice" in p for p in pr), "Q7 item 5: reciprocal PAIRED_RERUN rows do not hide a completed failed pair")
# a PAIRED_RERUN written BEFORE the trigger it names
LATE = [A("RESERVE", "shared", 1), A("START", "shared", 1), A("END", "shared", 1, ok_end("Q10_c01_s_a1")), A("PAIRED_RERUN", "shared", 1, "partner"),
        A("RESERVE", "bounded", 1), A("START", "bounded", 1), A("END", "bounded", 1, "result=VOID ring_sha256=%s reason=late" % SHA("v"))]
pr = jp(drop=is_c1, extra=LATE + PAIR2)
check(any("not justified" in p for p in pr), "Q7 item 5: a PAIRED_RERUN whose trigger comes LATER in the file is not justified")
# INTERRUPTED (no readable ring) is a trigger
INT = [A("RESERVE", "bounded", 1), A("START", "bounded", 1), A("INTERRUPTED", "bounded", 1, "START without END at resume; no readable ring"),
       A("RESERVE", "shared", 1), A("START", "shared", 1), A("END", "shared", 1, ok_end("Q10_c01_s_a1")), A("PAIRED_RERUN", "shared", 1, "partner")]
check(jp(drop=is_c1, extra=INT + PAIR2) == [], "Q7 item 5: an INTERRUPTED attempt justifies the partner's PAIRED_RERUN")
# the reason must be in the END row of a VOID
NOREASON = [A("RESERVE", "bounded", 1), A("START", "bounded", 1), A("END", "bounded", 1, "result=VOID ring_sha256=%s" % SHA("v"))] + VOID1[3:] + [A("PAIRED_RERUN", "shared", 1, "p")]
pr = jp(drop=is_c1, extra=NOREASON + PAIR2)
check(any("carries no reason" in p for p in pr), "Q7 item 5: an END that is not PASS or FAIL must carry its reason in the same row")
# event order
pr = jp(mutate=lambda recs: [r for r in recs if not (r[0] == "RESERVE" and r[7] == "Q10_c01_b_a1")])
check(any("no RESERVE" in p or "out of order" in p for p in pr), "Q7 item 5: a START with no RESERVE before it is an event-order problem")
pr = jp(mutate=lambda recs: [r for r in recs if not (r[0] == "START" and r[7] == "Q10_c01_b_a1")])
check(any("out of order" in p for p in pr), "Q7 item 5: an END that does not follow a START is an event-order problem")
# the counted ring's hash
pr = jp(mutate=lambda recs: [(r[:8] + ("result=PASS ring_sha256= reason=",)) if r[0] == "END" and r[7] == "Q10_c01_b_a1" else r for r in recs])
check(any("no ring hash" in p for p in pr), "Q7 item 5: a counted attempt without a ring hash in the journal is a problem")
# the SCHEDULE row covers the metadata
pr = jp(sched_detail="sha256=%s meta_sha256=%s" % (tsv_sha, "0" * 64))
check(any("schedule.meta" in p for p in pr), "Q7 item 6: the SCHEDULE row covers schedule.meta: a different hash is a problem")
pr = jp(sched_detail="sha256=%s" % tsv_sha)
check(any("schedule.meta" in p for p in pr), "Q7 item 6: a SCHEDULE row without the metadata hash is a problem")
# the abandoned attempts are listed
jpath = write_journal(os.path.join(D, "j3.tsv"), drop=is_c1, extra=VOID1 + [A("PAIRED_RERUN", "shared", 1, "partner build was VOID")] + PAIR2)
ab = ck.journal_abandoned(jpath)
check(len(ab) == 2 and any("Q10_c01_b_a1" in x and "VOID" in x and "tolerance" in x for x in ab) and any("Q10_c01_s_a1" in x and "paired rerun" in x for x in ab),
      "Q7 item 5: every abandoned attempt is listed with its result, reason and pairing (%s)" % ab)
r = run([PY, "-I", CHECK, "--journal", jpath, "--schedule-dir", SD, "--no-fail-exit", os.path.join(D, "no.ring")])
sys.exit(finish("Checker-Q6"))
