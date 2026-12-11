"""Q6 item 2, Q7 item 4: tools/qnx/matrix.py with a stand-in trial command (no guest): the journal is append-only and written before each launch, an
attempt directory is never reused, a trial with no ring and a trial killed in the middle stay in the journal with their reasons and their PAIR
runs again with the same seed and offset, and the journal ends complete.  POSIX only (it kills a process group).  Synthetic rings."""
import json
import os
import shlex
import shutil
import signal
import subprocess
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import importlib.util

print("Matrix runner journal tests (stand-in trials)")
if os.name == "nt":
    print("  NOT RUN: needs POSIX (process groups)")
    sys.exit(0)
MX = os.path.join(ROOT, "tools", "qnx", "matrix.py")
STUB = os.path.join(ROOT, "tests", "matrix_stub.py")
spec = importlib.util.spec_from_file_location("kc_check_q6m", CHECK)
ck = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ck)
D = mkdir("matrix")


def jrows(out):
    return [l.rstrip("\n").split("\t") for l in open(os.path.join(out, "journal.tsv")).read().splitlines()[1:]]


def start(out, extra_env=None, wait=True):
    env = dict(os.environ, KC_CLOCK_GUARD="off", KC_TRIAL_CMD=" ".join(shlex.quote(x) for x in (sys.executable, STUB)))
    env.update(extra_env or {})
    p = subprocess.Popen([sys.executable, "-I", MX, out, "--tag", "T", "--runs", "1", "--duration-s", "7.5"], env=env,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
    if wait:
        o = p.communicate(timeout=300)[0]
        return p, o
    return p, None


def expected_problems(pr):
    """What a --runs 1 smoke schedule always lacks: the spec's counts, and rings that were not given to the checker."""
    return [x for x in pr if "completed" not in x and not x.startswith("counted attempts")]


# 1. a trial with no ring: the reason is in the END row, the PAIR runs again as attempt 2 with the same seed and offset
out = os.path.join(D, "a")
shutil.rmtree(out, ignore_errors=True)
p, o = start(out, {"KC_STUB_NORING": "T10_k01_s"})
rows = jrows(out)
ev = [(r[2], r[7], r[8]) for r in rows]
ends = {(r[7], r[8]): r[10] for r in rows if r[2] == "END"}
check(ends.get(("T10_k01_s", "1"), "").startswith("result=NO_RING") and "reason=no ring" in ends.get(("T10_k01_s", "1"), ""), "a trial that returned no ring has ONE END row with the result and the reason")
check(not any(r[2] in ("VOID", "INTERRUPTED") for r in rows), "no separate reason row exists for it (the reason cannot be lost between two writes)")
check(("PAIRED_RERUN", "T10_k01_b", "1") in ev, "its partner's good attempt is journaled PAIRED_RERUN: the pair runs again")
check(("RESERVE", "T10_k01_b", "2") in ev and ("START", "T10_k01_b", "2") in ev and ("START", "T10_k01_s", "2") in ev, "both builds reserve and start attempt 2")
k1 = open(os.path.join(out, "attempts", "T10_k01_b_a1", "T10_k01_b_a1.kcm")).read().splitlines()
k2 = open(os.path.join(out, "attempts", "T10_k01_b_a2", "T10_k01_b_a2.kcm")).read().splitlines()
pick = lambda L: [l for l in L if l.split("=")[0] in ("seed", "phase", "offset_ms", "fault", "build")]
check(pick(k1) == pick(k2), "the rerun has the same seed, phase and offset as the first attempt")
check(os.path.isdir(os.path.join(out, "attempts", "T10_k01_b_a1")) and os.path.isdir(os.path.join(out, "attempts", "T10_k01_b_a2")),
      "the first attempt's directory is still there beside the second (never reused)")
pr = expected_problems(ck.journal_problems(os.path.join(out, "journal.tsv"), out, []))
check(pr == [], "the journal checker finds nothing wrong with it (%s)" % pr[:2])
ab = ck.journal_abandoned(os.path.join(out, "journal.tsv"))
check(any("T10_k01_s_a1" in x and "NO_RING" in x for x in ab) and any("T10_k01_b_a1" in x and "paired rerun" in x for x in ab), "both abandoned attempts are listed")

# 2. the Python process (and only it) killed at each step; the trial it left may still be running; resume completes the journal
STEPS = ["after_reserve", "after_mkdir", "after_start", "after_popen", "after_launch", "after_trial", "after_end"]
for step in STEPS:
    out = os.path.join(D, "k_" + step)
    shutil.rmtree(out, ignore_errors=True)
    env = {"KC_MATRIX_DIE_AT": step}
    if step in ("after_launch", "after_popen"):
        env["KC_STUB_HANG_FIRST"] = "1"            # the trial blocks: it outlives the runner unless the resume stops it
    p, o = start(out, env)
    check(p.returncode == -signal.SIGKILL, "%s: the runner died by SIGKILL at the step" % step)
    before = jrows(out)
    pidfile = os.path.join(out, "stub.pid")
    leftover = None
    if step in ("after_launch", "after_popen"):
        for _ in range(100):
            if os.path.exists(os.path.join(out, "stub.pid")):
                break
            time.sleep(0.1)
        leftover = int(open(pidfile).read()) if os.path.exists(pidfile) else None
        check(leftover is not None and os.path.exists("/proc/%d" % leftover), "%s: the trial of the dead runner is still alive (the premise)" % step)
        check(os.path.exists(os.path.join(out, "active.json")), "%s: the child had already written its identity (active.json), the runner died before it could" % step)
    p, o = start(out)
    check(p.returncode == 0, "%s: resume ran to the end (rc %s)" % (step, p.returncode))
    rows = jrows(out)
    check(rows[:len(before)] == before, "%s: resume appended only, every earlier line unchanged" % step)
    if leftover is not None:
        time.sleep(0.5)
        check(not os.path.exists("/proc/%d" % leftover) or open("/proc/%d/stat" % leftover).read().split(")")[-1].split()[0] == "Z", "%s: the earlier runner's trial was stopped before the resume" % step)
    pr = expected_problems(ck.journal_problems(os.path.join(out, "journal.tsv"), out, []))
    check(pr == [], "%s: the journal checker finds no order, reason or run-twice problem after the resume (%s)" % (step, pr[:2]))
    check(o.count("matrix finished") == 1 and os.path.exists(os.path.join(out, "aggregate.json")), "%s: the runner finished and wrote the aggregate" % step)
    if step in ("after_launch", "after_popen", "after_trial", "after_start"):
        # Q8 item 1: an attempt with no END is INTERRUPTED and NEVER completed, even when its directory holds a finished ring and .done
        first_runs = [r for r in rows if r[2] == "INTERRUPTED"]
        check(first_runs and not any(r[2] == "END" and r[8] == first_runs[0][8] and r[7] == first_runs[0][7] for r in rows),
              "%s: the unfinished attempt is INTERRUPTED, with no END row ever written for it, and its pair ran again" % step)
    dirs = sorted(os.listdir(os.path.join(out, "attempts")))
    check(len(dirs) == len(set(dirs)), "%s: no attempt directory was reused" % step)

# 2b. Q8 item 1: END only for evidence of THIS attempt: a ring without .done, and a ring for another run id, are NO_RING, not a FAIL
for var, text in (("KC_STUB_NODONE", "no .done"), ("KC_STUB_WRONGID", "is for run WRONG_ID")):
    out = os.path.join(D, "bad_" + var)
    shutil.rmtree(out, ignore_errors=True)
    p, o = start(out, {var: "T10_k01_s"})
    ends = {(r[7], r[8]): r[10] for r in jrows(out) if r[2] == "END"}
    e = ends.get(("T10_k01_s", "1"), "")
    check(e.startswith("result=NO_RING") and text in e, "%s: the END is NO_RING with the reason (%s)" % (var, e[:90]))
    check(("RESERVE", "T10_k01_s", "2") in [(r[2], r[7], r[8]) for r in jrows(out)], "%s: the pair ran again" % var)

# 2c. the guest listing (guest_quiesce.sh) with a stand-in ssh: a failed or empty listing is NOT quiet
FAKE = os.path.join(D, "fakebin")
os.makedirs(FAKE, exist_ok=True)
open(os.path.join(FAKE, "ssh"), "w").write("""#!/bin/bash
# stand-in for ssh: the mode comes from $FAKE_MODE; kill commands are recorded
cmd="${@: -1}"
case "$cmd" in
  kill*) echo "$cmd" >> "$FAKE_LOG"; echo killed > "$FAKE_STATE"; exit 0 ;;
esac
case "$FAKE_MODE" in
  quiet) echo QUIESCE-END ;;
  pidinfail) echo QUIESCE-PIDIN-FAILED ;;
  empty) echo QUIESCE-PIDIN-EMPTY ;;
  silent) exit 255 ;;
  busy) if [ -f "$FAKE_STATE" ]; then echo QUIESCE-END; else echo "4242 /data/kc/bin/supervisor"; echo QUIESCE-END; fi ;;
  stuck) echo "4242 /data/kc/bin/supervisor"; echo QUIESCE-END ;;
esac
""")
os.chmod(os.path.join(FAKE, "ssh"), 0o755)


def quiesce_sh(mode):
    st, lg = os.path.join(D, "fake.state"), os.path.join(D, "fake.log")
    for f in (st, lg):
        if os.path.exists(f):
            os.remove(f)
    r = subprocess.run(["bash", os.path.join(ROOT, "tools", "qnx", "guest_quiesce.sh")], capture_output=True, text=True, timeout=60,
                       env=dict(os.environ, PATH=FAKE + ":" + os.environ["PATH"], KC_SSH_OPTS="", FAKE_MODE=mode, FAKE_STATE=st, FAKE_LOG=lg))
    return r.returncode, r.stdout, os.path.exists(lg)
rc, so, _ = quiesce_sh("quiet")
check(rc == 0 and "guest quiet" in so, "guest_quiesce: a listing that shows procnto and nothing of ours is quiet (positive control)")
rc, so, _ = quiesce_sh("pidinfail")
check(rc == 1 and "could not be read" in so, "guest_quiesce: a failed pidin is NOT quiet (the old script said quiet)")
rc, so, _ = quiesce_sh("empty")
check(rc == 1 and "could not be read" in so, "guest_quiesce: a listing without procnto is NOT quiet")
rc, so, _ = quiesce_sh("silent")
check(rc == 1, "guest_quiesce: no answer is NOT quiet")
rc, so, killed = quiesce_sh("busy")
check(rc == 0 and killed, "guest_quiesce: a process of ours is killed, and only a LATER successful listing that shows none is quiet")
rc, so, killed = quiesce_sh("stuck")
check(rc == 1 and killed and "still running" in so, "guest_quiesce: a process that survives five rounds refuses")

# 2d. the remote half of that listing, run here with a stand-in pidin
import re
LIST = re.search(r"^LIST='(.*)'$", open(os.path.join(ROOT, "tools", "qnx", "guest_quiesce.sh")).read(), re.M).group(1)
for mode, want in (("ok", ["QUIESCE-END"]), ("fail", ["QUIESCE-PIDIN-FAILED"]), ("noproc", ["QUIESCE-PIDIN-EMPTY"]), ("ours", ["77 /data/kc/bin/planner", "QUIESCE-END"])):
    open(os.path.join(FAKE, "pidin"), "w").write("""#!/bin/bash
case "$FAKE_PIDIN" in
  ok) echo "1 /proc/boot/procnto" ;;
  fail) exit 1 ;;
  noproc) echo "" ;;
  ours) echo "1 /proc/boot/procnto"; echo "77 /data/kc/bin/planner" ;;
esac
""")
    os.chmod(os.path.join(FAKE, "pidin"), 0o755)
    r = subprocess.run(["bash", "-c", LIST], capture_output=True, text=True, env=dict(os.environ, PATH=FAKE + ":" + os.environ["PATH"], FAKE_PIDIN=mode))
    got = r.stdout.split()
    check(got == [w for x in want for w in x.split()], "remote listing with pidin '%s' prints %s (got %s)" % (mode, want, r.stdout.split()))

# 3. a live earlier runner (its lock held) is refused; a trial that cannot be stopped refuses the resume
out = os.path.join(D, "lock")
shutil.rmtree(out, ignore_errors=True)
os.makedirs(out)
import fcntl
lk = open(os.path.join(out, "runner.lock"), "a+")
fcntl.flock(lk, fcntl.LOCK_EX | fcntl.LOCK_NB)
p, o = start(out)
check(p.returncode == 2 and "runner.lock" in o and not os.path.exists(os.path.join(out, "journal.tsv")), "a second runner is refused while the first holds the lock, and writes nothing")
fcntl.flock(lk, fcntl.LOCK_UN)
out = os.path.join(D, "guest")
shutil.rmtree(out, ignore_errors=True)
p, o = start(out, {"KC_MATRIX_DIE_AT": "after_start"})
before = jrows(out)
p, o = start(out, {"KC_QUIESCE_CMD": "false"})
check(p.returncode == 2 and "could not be quiesced" in o and jrows(out) == before, "a guest that cannot be quiesced refuses the resume and the journal is untouched")

# 4. the clock guard (Q7 item 8c): a refusal stops the runner BEFORE an attempt is reserved; scored runs cannot turn the guard off
out = os.path.join(D, "guard_refuse")
shutil.rmtree(out, ignore_errors=True)
p, o = start(out, {"KC_CLOCK_GUARD": "on", "KC_GUARD_CMD": "false"})
rows = jrows(out) if os.path.exists(os.path.join(out, "journal.tsv")) else []
check(p.returncode == 3 and "clock guard refuses" in o and not any(r[2] in ("RESERVE", "START") for r in rows) and not os.path.isdir(os.path.join(out, "attempts")),
      "a guard that refuses stops the runner before any attempt is reserved: no RESERVE, no directory, exit 3")
ok_guard = os.path.join(D, "guard_ok.sh")
open(ok_guard, "w").write("#!/bin/sh\necho '{}' > \"$2\"\nexit 0\n")
os.chmod(ok_guard, 0o755)
out = os.path.join(D, "guard_ok")
shutil.rmtree(out, ignore_errors=True)
p, o = start(out, {"KC_CLOCK_GUARD": "on", "KC_GUARD_CMD": shlex.quote(ok_guard), "KC_STUB_WANT_PRE": "1"})
check(p.returncode == 0 and o.count("matrix finished") == 1, "a guard that passes lets the runner go on")
out = os.path.join(D, "guard_off_scored")
shutil.rmtree(out, ignore_errors=True)
env = dict(os.environ, KC_CLOCK_GUARD="off", KC_TRIAL_CMD=" ".join(shlex.quote(x) for x in (sys.executable, STUB)))
r_ = subprocess.run([sys.executable, "-I", MX, out, "--tag", "T", "--runs", "1", "--duration-s", "7.5", "--scored", "1", "--period-ms", "10", "--prereg", frozen_prereg(10)],
                    env=env, capture_output=True, text=True, timeout=120)
check(r_.returncode == 3 and "KC_CLOCK_GUARD=off in a scored matrix" in r_.stderr, "KC_CLOCK_GUARD=off in a scored matrix is refused")
sys.exit(finish("Matrix"))
