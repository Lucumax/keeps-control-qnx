"""Q7 checker tests: item 3 (the injection instant is the supervisor's stamp of the successful dispatch), item 2 (the frozen period),
item 8 (clock guard).  Synthetic rings and fabricated per-ring results: they prove the checker's logic, not QNX behaviour."""
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g

D = mkdir("q7")
print("Checker Q7 regression tests")

# ---- item 3: the injection instant
MF = os.path.join(D, "trial.kcm")
open(MF, "w", newline="").write("kcm 1\nrun_id=Q7-M\nbuild=bounded\nperiod_ms=5\nduration_s=7.5\nseed=207\nplan=builtin\nfault=kill\nphase=descent\noffset_ms=400\nscored=1\n")


def mring(name, delay_ms=0.2, dispatch=True, off=400.0):
    r = g.make_run("kill", name, target=True, seed=207)
    g.add_manifest(r, MF, phase="descent", offset_ms=off, dispatch_delay_ms=delay_ms, dispatch=dispatch)
    return r


def cli(ring, name, *extra):
    p = ring.write(os.path.join(D, name + ".ring"))
    jp = os.path.join(D, name + ".json")
    if os.path.exists(jp):
        os.remove(jp)
    r = run([PY, "-I", CHECK, p, "--json", jp, "--expect", "kill", *extra])
    return (json.load(open(jp)) if os.path.exists(jp) else None), r


j, r = cli(mring("Q7-M"), "disp_ok", "--manifest", MF)
check(j["result"] == "PASS" and j["offset_in_tolerance"] is True, "Q7 item 3: a request on time and a prompt dispatch: the offset is in tolerance")
# the reviewer's case: FAULT_REQ is exactly on time, the signal is delivered 80 ms later
j, r = cli(mring("Q7-M", delay_ms=80.0), "disp_late", "--manifest", MF)
check(j["result"] == "VOID" and j["offset_in_tolerance"] is False and r.returncode == 3,
      "Q7 item 3: a timely FAULT_REQ with the dispatch 80 ms later is VOID: the offset is judged on the dispatch")
j, r = cli(mring("Q7-M", dispatch=False), "disp_none", "--manifest", MF)
check(j["result"] == "VOID" and any("dispatch" in l["name"] and not l["pass"] for l in j["lines"]), "Q7 item 3: a target ring with no dispatch event has no injection instant: VOID")
rr = mring("Q7-M")
for e in rr.events(g.EV_FAULT_DISPATCH):
    e["a"] = 2                                     # the supervisor dispatched a HANG although the manifest says kill
j, r = cli(rr, "disp_wrong", "--manifest", MF)
check(j["result"] == "VOID", "Q7 item 3: a dispatch of another fault than the manifest's gives no injection instant")

# ---- item 2: the frozen period
import hashlib
import importlib.util
spec = importlib.util.spec_from_file_location("kc_q7", CHECK)
ck = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ck)
import test_checker_r2_lib as r2
a = r2.agg(r2.matrix_results())
check(a["scored"] and not a["problems"], "Q7 item 2: positive control: a matrix at the frozen 10 ms is scored")
a = r2.agg(r2.matrix_results(), frozen=None)
check(not a["scored"] and any("no frozen period" in p for p in a["problems"]), "Q7 item 2: no frozen period (a DRAFT preregistration): nothing is scored")
rs = r2.matrix_results(period=8.0)
a = r2.agg(rs)
check(not a["scored"] and any("frozen 10 ms" in p and "8" in p for p in a["problems"]), "Q7 item 2: the reviewer's case: an all-8-ms matrix against a frozen 10 ms is not scored")
real = os.path.join(ROOT, "results", "PREREGISTRATION.md")
check(ck.SCHEDULE.prereg_frozen(real)[0] is None, "Q7 item 2: the real preregistration is DRAFT and UNSET: the tools refuse a scored run")
for status, period, ok in (("FROZEN", "10", 10), ("DRAFT", "10", None), ("FROZEN", "UNSET", None), ("FROZEN", "0", None), ("FROZEN", "10.5", None), ("FROZEN", "1000", None)):
    pth = frozen_prereg(period, status, "p_%s_%s.md" % (status, period))
    check(ck.SCHEDULE.prereg_frozen(pth)[0] == ok, "Q7 item 2: PREREG_STATUS %s, FROZEN_PERIOD_MS %s -> %s" % (status, period, ok))
twice = os.path.join(D, "twice.md")
open(twice, "w").write("PREREG_STATUS: FROZEN\nFROZEN_PERIOD_MS: 10\nPREREG_STATUS: DRAFT\n")
check(ck.SCHEDULE.prereg_frozen(twice)[0] is None, "Q7 item 2: a repeated status line is refused")
# the CLI refuses outright
rp = g.make_run("control", "Q7-C", target=True, seed=101).write(os.path.join(D, "c.ring"))
r = run([PY, "-I", CHECK, rp, "--scored", "--no-fail-exit"])
check(r.returncode == 2 and "--scored refused" in r.stderr, "Q7 item 2: check.py --scored refuses against the DRAFT preregistration (exit 2)")
r = run([PY, "-I", CHECK, rp, "--scored", "--prereg", frozen_prereg(10), "--no-fail-exit"])
check(r.returncode == 0 and "UNSCORED" in r.stdout, "Q7 item 2: with a frozen preregistration the check runs (and this single ring is UNSCORED)")
# the runner refuses (matrix.py drives the guest from WSL or Linux: it needs POSIX, fcntl and process groups)
MX = os.path.join(ROOT, "tools", "qnx", "matrix.py")
if os.name == "nt":
    print("  NOT RUN: the two matrix.py checks need POSIX (fcntl)")
else:
    out = os.path.join(D, "mx_refuse")
    r = run([PY, "-I", MX, out, "--scored", "1", "--period-ms", "10"])
    check(r.returncode == 2 and "refusing a scored matrix" in r.stderr and not os.path.exists(os.path.join(out, "journal.tsv")), "Q7 item 2: matrix.py --scored 1 refuses against the DRAFT preregistration and writes nothing")
    r = run([PY, "-I", MX, out, "--scored", "1", "--period-ms", "8", "--prereg", frozen_prereg(10)])
    check(r.returncode == 2 and "frozen period is 10" in r.stderr, "Q7 item 2: matrix.py --scored 1 at another period than the frozen one refuses")
sys.exit(finish("Checker-Q7"))
