"""Q7 item 6: input checks.  The tag, period, duration and run count reach file names and shell text that runs as root on the guest.
tools/qnx/schedule.py and matrix.py validate them once; the shell scripts refuse a run id outside [A-Za-z0-9_]{1,31}; schedule files are
created exclusively.  Nothing here touches a guest: the scripts must refuse BEFORE they reach ssh."""
import os
import shutil
import subprocess
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

print("Q7 input checks")
SCH = os.path.join(ROOT, "tools", "qnx", "schedule.py")
MX = os.path.join(ROOT, "tools", "qnx", "matrix.py")
D = mkdir("q7_inputs")


def sched(out, *args):
    shutil.rmtree(out, ignore_errors=True)
    return run([PY, "-I", SCH, out, *args])


GOOD = ["--tag", "Tq1", "--period-ms", "10", "--duration-s", "60", "--runs", "1"]
r = sched(os.path.join(D, "ok"), *GOOD)
check(r.returncode == 0 and os.path.exists(os.path.join(D, "ok", "schedule.tsv")), "positive control: a plain tag, period and duration make a schedule")
for tag in ("a;touch X", "a b", "x$(id)", "", "ABCDEFGHIJKLM", "a/b", "a\nb", "t`id`", "a'b", "a\"b"):
    out = os.path.join(D, "badtag")
    r = sched(out, "--tag", tag, "--period-ms", "10", "--runs", "1")
    check(r.returncode == 2 and not os.path.exists(os.path.join(out, "schedule.tsv")), "tag %r is refused and nothing is written" % tag)
for per in ("abc", "-5", "0", "1e9", "10.5", "101", "nan", "inf", "10;id", ""):
    out = os.path.join(D, "badper")
    r = sched(out, "--tag", "T", "--period-ms", per, "--runs", "1")
    check(r.returncode == 2 and not os.path.exists(os.path.join(out, "schedule.tsv")), "period %r is refused" % per)
for dur in ("abc", "0", "-1", "99999", "nan", "1;id", "7.55"):
    out = os.path.join(D, "baddur")
    r = sched(out, "--tag", "T", "--duration-s", dur, "--runs", "1")
    check(r.returncode == 2 and not os.path.exists(os.path.join(out, "schedule.tsv")), "duration %r is refused" % dur)
r = sched(os.path.join(D, "badruns"), "--tag", "T", "--runs", "-3")
check(r.returncode == 2, "runs -3 is refused")
r = sched(os.path.join(D, "badruns"), "--tag", "T", "--runs", "999")
check(r.returncode == 2, "runs 999 is refused")
# the matrix runner validates the same way and writes nothing (matrix.py needs POSIX: fcntl)
if os.name == "nt":
    print("  NOT RUN: the matrix.py check needs POSIX (fcntl)")
else:
    out = os.path.join(D, "mx_bad")
    shutil.rmtree(out, ignore_errors=True)
    r = run([PY, "-I", MX, out, "--tag", "x;id", "--period-ms", "10"])
    check(r.returncode == 2 and not os.path.exists(os.path.join(out, "journal.tsv")), "matrix.py refuses a bad tag before it writes a journal")
# exclusive creation: an existing schedule is not rewritten
out = os.path.join(D, "excl")
sched(out, *GOOD)
before = open(os.path.join(out, "schedule.tsv"), "rb").read()
r = run([PY, "-I", SCH, out, "--tag", "Tq2", "--period-ms", "5", "--runs", "1"])
check(r.returncode == 2 and open(os.path.join(out, "schedule.tsv"), "rb").read() == before, "a second schedule in the same directory is refused, the first is untouched")
# a manifest is created exclusively too
shutil.rmtree(os.path.join(D, "man"), ignore_errors=True)
r = run([PY, "-I", SCH, out, "--emit", "Tq110_k01_b", "--attempt", "1", "--into", os.path.join(D, "man")])
check(r.returncode == 0, "a manifest is written")
r = run([PY, "-I", SCH, out, "--emit", "Tq110_k01_b", "--attempt", "1", "--into", os.path.join(D, "man")])
check(r.returncode != 0, "the same manifest is not overwritten")
r = run([PY, "-I", SCH, out, "--emit", "x;id", "--attempt", "1", "--into", os.path.join(D, "man")])
check(r.returncode == 2, "--emit refuses a run id outside [A-Za-z0-9_]{1,31}")
# the shell scripts
if os.name != "nt":
    marker = os.path.join(D, "PWNED")
    for script, args in (("run_trial.sh", [os.path.join(D, "o"), "a;touch " + marker, "--build bounded"]),
                         ("run_trial.sh", [os.path.join(D, "o"), "x" * 32, "--build bounded"]),
                         ("run_trial.sh", [os.path.join(D, "o"), "", "--build bounded"]),
                         ("traced_trial.sh", [os.path.join(D, "o"), "a b", "kill", "10", "10"]),
                         ("traced_trial.sh", [os.path.join(D, "o"), "Good_1", "kill", "10;id", "10"])):
        env = dict(os.environ, KC_SSH_OPTS="-o ConnectTimeout=1", KC_GUEST_PORT="1")      # no guest on port 1: any ssh would fail, and not silently
        r = subprocess.run(["bash", os.path.join(ROOT, "tools", "qnx", script), *args], capture_output=True, text=True, env=env, timeout=60)
        check(r.returncode == 2 and "refusing" in r.stderr and not os.path.exists(marker), "%s refuses %r before it reaches ssh" % (script, args[1:3]))
    mf = os.path.join(D, "bad.kcm")
    open(mf, "w", newline="").write("kcm 1\nrun_id=a;touch %s\nfault=none\n" % marker)
    r = subprocess.run(["bash", os.path.join(ROOT, "tools", "qnx", "manifest_trial.sh"), os.path.join(D, "o"), mf], capture_output=True, text=True, env=dict(os.environ, KC_SSH_OPTS="-o ConnectTimeout=1", KC_GUEST_PORT="1"), timeout=60)
    check(r.returncode == 2 and "refusing" in r.stderr and not os.path.exists(marker), "manifest_trial.sh refuses a manifest whose run id is shell text")
    open(mf, "w", newline="").write("kcm 1\nrun_id=Good1\nfault=none;id\n")
    r = subprocess.run(["bash", os.path.join(ROOT, "tools", "qnx", "manifest_trial.sh"), os.path.join(D, "o"), mf], capture_output=True, text=True, env=dict(os.environ, KC_SSH_OPTS="-o ConnectTimeout=1", KC_GUEST_PORT="1"), timeout=60)
    check(r.returncode == 2 and "refusing" in r.stderr, "manifest_trial.sh refuses a fault that is not one of none, kill, hang, flood")

# ---- abuse.sh's verdict (Q7 item 9): a missing check row fails; a declared hold needs a recorded HOLD
AV = os.path.join(ROOT, "tools", "qnx", "abuse_verdict.py")
NAMES = ["missed + missing releases", "late commits (more than P/2 after release)", "commits above A_max", "outside envelope", "conflicting release records",
         "every FENCE was published", "zero invalid commands applied", "the door's own classifier", "the classifier saw every request",
         "applied commands carry sequence numbers", "after every planner loss"]


def verdict(lines_extra=(), drop=(), fault="none", hold=0):
    j = {"lines": [{"name": n, "pass": True} for n in NAMES if not any(n.startswith(d) for d in drop)] + list(lines_extra), "header_fault": fault, "hold_commits_after_fault": hold}
    p = os.path.join(D, "av.json")
    json.dump(j, open(p, "w"))
    return subprocess.run([PY, "-I", AV, p], capture_output=True, text=True).stdout


v = verdict()
check("VERDICT OK" in v, "positive control: every named row present and passing, no fault: OK")
v = verdict(drop=("outside envelope",))
check("VERDICT FAIL" in v and "keep-out-row-missing" in v, "a missing check row FAILS the verdict (the old code printed 'not applicable' and passed)")
v = verdict(fault="hang", lines_extra=[{"name": "supervisor alert within 250 ms", "pass": True}, {"name": "restart: t_f to first applied", "pass": False}], hold=0)
check("VERDICT FAIL" in v and "recovery" in v, "a declared hold with NO recorded HOLD commit fails")
v = verdict(fault="hang", lines_extra=[{"name": "supervisor alert within 250 ms", "pass": True}, {"name": "restart: t_f to first applied", "pass": False}], hold=40)
check("VERDICT OK" in v and "40 HOLD commits" in v, "a declared hold with recorded HOLD commits is accepted")
sys.exit(finish("Q7-inputs"))
