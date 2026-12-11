#!/usr/bin/env python3
"""The SPEC section 7 schedule on the running guest, with an append-only journal (Q6 item 2, Q7 item 4).  Standard library only.

    python3 -I tools/qnx/matrix.py OUTDIR [--tag R] [--period-ms 10] [--scored 0|1] [--duration-s 60] [--runs N]

OUTDIR must be under private/ (git-ignored).  Everything the runner does goes into OUTDIR/journal.tsv, appended and synced BEFORE the
thing it announces happens:
  SCHEDULE      once: sha256 of schedule.tsv (the slots, in run order, from tools/qnx/schedule.py) and meta_sha256 of schedule.meta
  RESERVE       an attempt is about to get its directory OUTDIR/attempts/BASE_aN, which is never reused or overwritten
  START         the directory exists and the trial is about to be launched
  END           the attempt finished: `result=PASS|FAIL|VOID|NO_RING|UNREADABLE ring_sha256=... reason=...`, ONE row, written once: the
                result and the reason in the same write (a crash cannot separate them)
  INTERRUPTED   written at resume for an attempt with a RESERVE or START and no END (no readable ring came back from it)
  PAIRED_RERUN  written after an attempt's END when the OTHER build's SAME attempt has a trigger (VOID, no ring, INTERRUPTED): the pair is
                run again.  host/check.py refuses a PAIRED_RERUN whose trigger is not there, earlier in the file.
A slot is done when the last pair attempt has an END with PASS or FAIL on both builds.  If a side has a trigger the PAIR (same cell, both
builds, same seed, phase and offset) runs again as attempt N+1, at most three attempts; a build that has no attempt N yet (the runner died
between the two builds) runs its attempt N instead.  A FAIL is a result and stays counted.
Resume = run the same command again.  Before it does anything the runner makes sure no trial of the earlier runner is alive: the lock
OUTDIR/runner.lock is flock'ed for the life of a runner (a second live runner is refused), the trial's process group recorded in
OUTDIR/active.json is stopped on the host (and checked dead), and the guest is quiesced (tools/qnx/guest_quiesce.sh: the launcher and every
process of the run are stopped and verified gone; KC_QUIESCE_CMD replaces it).  If any of it cannot be stopped the runner REFUSES.  Then
nothing is deleted: an attempt with no END becomes INTERRUPTED, always (Q8 item 1: an old attempt is NEVER completed on resume, whatever is in its
directory; this rule does not look at the outcome), and its PAIR runs again.  The child's identity is written by the CHILD itself between fork and exec,
before the trial command can start anything, so a runner that dies at any point leaves a record that stops the orphan.  A failed process listing is
"not quiet".  END is written only after OUTDIR/attempts/RUN/RUN.done exists, the ring's run id is the attempt's and the checker's output is for the
sha256 of that very ring.
The total of trials comes from the journal; host/check.py --journal refuses a scored verdict if a trial is missing or was run twice
without a verified reason.  KC_TRIAL_CMD replaces the guest trial script (tests): it is called as CMD DIR MANIFEST.
KC_MATRIX_DIE_AT=STEP (tests only): the runner kills itself with SIGKILL the first time it reaches STEP, one of after_reserve,
after_mkdir, after_start, after_launch, after_trial, after_end."""
import argparse
import fcntl
import hashlib
import json
import os
import shlex
import shutil
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import schedule as sch                      # noqa: E402

COLS = ["seq", "utc", "event", "slot", "cell", "i", "build", "base", "attempt", "run_id", "detail"]
OK = ("PASS", "FAIL")
TRIGGER = ("VOID", "NO_RING", "UNREADABLE", "INTERRUPTED")
MAX_ATTEMPTS = 3


def utc():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


class Journal:
    def __init__(self, path):
        self.path = path

    def rows(self):
        if not os.path.exists(self.path):
            return []
        out = []
        for ln in open(self.path, encoding="utf-8"):
            p = ln.rstrip("\r\n").split("\t")
            if p and p[0] != "seq":
                out.append(dict(zip(COLS, p + [""] * (len(COLS) - len(p)))))
        return out

    def append(self, event, slot="", cell="", i="", build="", base="", attempt="0", run_id="", detail=""):
        detail = str(detail).replace("\t", " ").replace("\n", " ").replace("\r", " ")
        n = len(self.rows()) + 1
        new = not os.path.exists(self.path)
        with open(self.path, "a", encoding="utf-8", newline="") as f:
            if new:
                f.write("\t".join(COLS) + "\n")
            f.write("\t".join(str(x) for x in (n, utc(), event, slot, cell, i, build, base, attempt, run_id, detail)) + "\n")
            f.flush()
            os.fsync(f.fileno())

    def attempts(self):
        """(base, attempt) -> {state, result, ring_sha, run_id, paired, row}"""
        att = {}
        for r in self.rows():
            if r["event"] == "SCHEDULE":
                continue
            a = att.setdefault((r["base"], int(r["attempt"] or 0)), {"state": "NEW", "result": None, "ring_sha": None, "run_id": r["run_id"], "row": r, "paired": False})
            if r["event"] == "RESERVE":
                a["state"] = "RESERVE"
            elif r["event"] == "START":
                a["state"] = "START"
            elif r["event"] == "END":
                a["state"] = "END"
                a["result"] = r["detail"].split()[0].split("=", 1)[1] if r["detail"].startswith("result=") else "UNREADABLE"
                a["ring_sha"] = next((x.split("=", 1)[1] for x in r["detail"].split() if x.startswith("ring_sha256=")), "")
            elif r["event"] == "INTERRUPTED":
                a["state"], a["result"] = "INTERRUPTED", "INTERRUPTED"
            elif r["event"] == "PAIRED_RERUN":
                a["paired"] = True
        return att


def sha_file(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        h.update(f.read())
    return h.hexdigest()


def die_at(step):
    """Tests only (KC_MATRIX_DIE_AT): kill this process, and only this process, when it first reaches `step`."""
    if os.environ.get("KC_MATRIX_DIE_AT") == step:
        os.kill(os.getpid(), signal.SIGKILL)


def alive_group(pgid):
    try:
        os.killpg(pgid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def stop_group(pgid, wait_s=8.0):
    """SIGTERM, then SIGKILL, the process group of an earlier trial; True once nothing of it is left."""
    for sig, t in ((signal.SIGTERM, wait_s / 2), (signal.SIGKILL, wait_s)):
        if not alive_group(pgid):
            return True
        try:
            os.killpg(pgid, sig)
        except ProcessLookupError:
            return True
        t_end = time.time() + t
        while time.time() < t_end and alive_group(pgid):
            time.sleep(0.1)
    return not alive_group(pgid)


def quiesce(out, resume):
    """Before a resume: nothing of an earlier runner's trial may still be running on the host or on the guest.  Returns an error text or None."""
    act = os.path.join(out, "active.json")
    if os.path.exists(act):
        try:
            rec = json.load(open(act))
            pgid = int(rec["pgid"])
        except (OSError, ValueError, KeyError):
            return "active.json cannot be read: an earlier trial may still be running"
        if not stop_group(pgid):
            return "a trial of the earlier runner (process group %d) is alive on the host and could not be stopped" % pgid
        os.remove(act)
    if resume:
        cmd = os.environ.get("KC_QUIESCE_CMD")
        if cmd is None and os.environ.get("KC_TRIAL_CMD"):
            cmd = ""                                   # a stand-in trial command (tests) has no guest
        if cmd is None:
            cmd = "bash " + shlex.quote(os.path.join(HERE, "guest_quiesce.sh"))
        if cmd:
            r = subprocess.run(shlex.split(cmd), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if r.returncode != 0:
                return "the guest could not be quiesced (%s): %s" % (cmd, r.stdout.strip()[-200:])
    return None


def finish_attempt(out, row, base, attempt, jr, ring, mpath):
    """The ring and the .done are there: run the checker on the ring and write the ONE END row (result and reason together).  The checker's
    output must be fresh (the old file is removed first) and for this ring's sha256 and this attempt's run id."""
    rid = "%s_a%d" % (base, attempt)
    adir = os.path.join(out, "attempts", rid)
    cj = os.path.join(adir, "check.json")
    if os.path.exists(cj):
        os.remove(cj)
    with open(os.path.join(adir, "check.txt"), "w") as ct:
        subprocess.run([sys.executable, "-I", os.path.join(ROOT, "host", "check.py"), ring, "--manifest", mpath, "--expect",
                        row["cell"], "--json", cj, "--no-fail-exit"], stdout=ct, stderr=subprocess.STDOUT, check=False)
    try:
        res = json.load(open(cj))
        if res.get("run_id") != rid:
            jr.append("END", row["slot"], row["cell"], row["i"], row["build"], base, attempt, rid,
                      "result=NO_RING ring_sha256=%s reason=the ring is for run %s, not for this attempt %s" % (sha_file(ring), res.get("run_id"), rid))
            return "NO_RING"
        if res.get("sha256") != sha_file(ring):
            raise ValueError("the checker's output is not for this ring")
        result, why = res["result"], res.get("void_reason", "")
        if result == "VOID" and not why:
            why = "the checker voided the trial"
        if result not in OK and result != "VOID":
            result, why = "UNREADABLE", "the checker returned %s" % result
    except (OSError, ValueError, KeyError) as e:
        result, why = "UNREADABLE", "the checker could not read the ring (%s)" % e
    jr.append("END", row["slot"], row["cell"], row["i"], row["build"], base, attempt, rid, "result=%s ring_sha256=%s reason=%s" % (result, sha_file(ring), why))
    return result


def guard_pre(out, scored):
    """Q7 item 8c: before an attempt is even reserved, measure the clocks.  Returns (path of the measurement or None, error text or None).
    KC_CLOCK_GUARD=off is for unscored runs only; the guard's own file is then not needed (the trial writes the 'off' record)."""
    mode = os.environ.get("KC_CLOCK_GUARD", "on")
    if mode not in ("on", "off"):
        return None, "KC_CLOCK_GUARD must be on or off"
    if mode == "off":
        return None, "KC_CLOCK_GUARD=off in a scored matrix" if scored else None
    path = os.path.join(out, "guard_pre.json")
    cmd = shlex.split(os.environ["KC_GUARD_CMD"]) if os.environ.get("KC_GUARD_CMD") else [sys.executable, "-I", os.path.join(HERE, "clockguard.py")]
    r = subprocess.run(cmd + ["pre", path], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        return None, "the clock guard refuses to start a trial: %s" % r.stdout.strip()[-400:]
    return path, None


def run_trial(out, base, attempt, row, meta, jr, trial_cmd, guard_file=None):
    """One attempt of one build.  Returns its result word."""
    rid = "%s_a%d" % (base, attempt)
    adir = os.path.join(out, "attempts", rid)
    jr.append("RESERVE", row["slot"], row["cell"], row["i"], row["build"], base, attempt, rid)
    die_at("after_reserve")
    os.makedirs(adir, exist_ok=False)                       # never reused, never overwritten: an existing directory is an error
    die_at("after_mkdir")
    _, mpath = sch.emit(out, base, attempt, adir)
    jr.append("START", row["slot"], row["cell"], row["i"], row["build"], base, attempt, rid)
    die_at("after_start")
    with open(os.path.join(adir, "trial.log"), "w") as log:
        try:
            env = dict(os.environ)
            if guard_file:
                env["KC_GUARD_PRE"] = guard_file
            runner_pid = os.getpid()
            act = os.path.join(out, "active.json")

            def child_publishes_identity():
                """Runs in the child between fork and exec (Q8 item 1): its own process group, written down before the trial command exists."""
                os.setsid()
                tmp = act + ".part"
                with open(tmp, "w") as f:
                    json.dump({"runner_pid": runner_pid, "trial_pid": os.getpid(), "pgid": os.getpid(), "run_id": rid}, f)
                    f.flush()
                    os.fsync(f.fileno())
                os.replace(tmp, act)

            pr = subprocess.Popen(trial_cmd + [adir, mpath], stdout=log, stderr=subprocess.STDOUT, preexec_fn=child_publishes_identity, env=env)
            die_at("after_popen")
        except (OSError, subprocess.SubprocessError) as e:
            log.write("trial command failed to start: %s\n" % e)
            pr = None
        if pr is not None:
            die_at("after_launch")
            pr.wait()
            if alive_group(pr.pid):                         # anything the trial script left behind in its group goes with it
                stop_group(pr.pid)
            try:
                os.remove(os.path.join(out, "active.json"))
            except OSError:
                pass
    die_at("after_trial")
    ring = os.path.join(adir, rid + ".ring")
    if not os.path.isfile(ring) or not os.path.isfile(os.path.join(adir, rid + ".done")):
        why = "no ring came back from the trial" if not os.path.isfile(ring) else "the trial left a ring but no .done: it did not finish"
        jr.append("END", row["slot"], row["cell"], row["i"], row["build"], base, attempt, rid, "result=NO_RING ring_sha256= reason=%s" % why)
        die_at("after_end")
        return "NO_RING"
    result = finish_attempt(out, row, base, attempt, jr, ring, mpath)
    die_at("after_end")
    return result


def recover(out, jr, sched):
    """Resume: an attempt with a RESERVE or a START and no END becomes INTERRUPTED, whatever its directory holds (Q8 item 1).  It is never
    completed and never counted; its pair runs again.  An attempt directory with no journal row at all is reported, never reused."""
    for (base, n), a in sorted(jr.attempts().items()):
        if a["state"] in ("RESERVE", "START"):
            r = a["row"]
            jr.append("INTERRUPTED", r["slot"], r["cell"], r["i"], r["build"], base, n, a["run_id"],
                      "%s without END at resume: the runner or the guest stopped; the attempt is not completed and its pair runs again" % a["state"])
    adirs = os.path.join(out, "attempts")
    known = {"%s_a%d" % k for k in jr.attempts()}
    if os.path.isdir(adirs):
        for d in sorted(os.listdir(adirs)):
            if d not in known:
                print("attempt directory %s has no journal row: left alone, never reused" % d, file=sys.stderr)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("outdir")
    ap.add_argument("--tag", default="R")
    ap.add_argument("--period-ms", default="10")
    ap.add_argument("--duration-s", default="60")
    ap.add_argument("--scored", type=int, default=0, choices=[0, 1])
    ap.add_argument("--runs", type=int, default=0)
    ap.add_argument("--stop-after", type=int, default=0, help="tests: stop after this many attempts")
    ap.add_argument("--prereg", default=None, help="tests: another preregistration file")
    a = ap.parse_args(argv)
    a.tag, a.period_ms, a.duration_s, a.runs = sch.check_args(a.tag, a.period_ms, a.duration_s, a.runs)
    if a.scored:                                           # Q7 item 2: no scored run without the frozen period, and only at that period
        frozen, why = sch.prereg_frozen(a.prereg)
        if frozen is None:
            print("refusing a scored matrix: %s" % why, file=sys.stderr)
            return 2
        if str(a.period_ms) != str(frozen):
            print("refusing a scored matrix at period %s ms: the frozen period is %d ms" % (a.period_ms, frozen), file=sys.stderr)
            return 2
    out = os.path.abspath(a.outdir)
    os.makedirs(out, exist_ok=True)
    lock = open(os.path.join(out, "runner.lock"), "a+")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        print("another runner holds %s/runner.lock: refusing to start" % out, file=sys.stderr)
        return 2
    jr = Journal(os.path.join(out, "journal.tsv"))
    resume = bool(jr.rows())
    err = quiesce(out, resume)
    if err:
        print("refusing to resume: %s" % err, file=sys.stderr)
        return 2
    if not os.path.exists(os.path.join(out, "schedule.tsv")):
        if jr.rows():
            print("the journal exists but schedule.tsv does not: refusing to start", file=sys.stderr)
            return 2
        sch.main([out, "--period-ms", a.period_ms, "--duration-s", a.duration_s, "--tag", a.tag, "--scored", str(a.scored), "--runs", str(a.runs)])
    detail = "sha256=%s meta_sha256=%s" % (sha_file(os.path.join(out, "schedule.tsv")), sha_file(os.path.join(out, "schedule.meta")))
    rows = jr.rows()
    if not rows:
        jr.append("SCHEDULE", detail=detail)
    elif rows[0]["event"] != "SCHEDULE" or rows[0]["detail"] != detail:
        print("schedule.tsv or schedule.meta is not the one the journal recorded: refusing to continue", file=sys.stderr)
        return 2
    meta = sch.read_meta(out)
    sched = sch.read_rows(out)
    trial_cmd = shlex.split(os.environ["KC_TRIAL_CMD"]) if os.environ.get("KC_TRIAL_CMD") else ["bash", os.path.join(HERE, "manifest_trial.sh")]
    recover(out, jr, sched)
    print("matrix started %s, resume-able: run the same command again" % utc(), flush=True)
    by_slot = {}
    for r in sched:
        by_slot.setdefault(int(r["slot"]), {})[r["build"]] = r
    launched = 0
    builds = ("bounded", "shared")
    for slot in sorted(by_slot):
        pair = by_slot[slot]
        while True:
            att = jr.attempts()
            nums = [n for (b, n) in att if b in (pair["bounded"]["run"], pair["shared"]["run"])]
            n = max(nums) if nums else 1
            st = {b: att.get((pair[b]["run"], n)) for b in builds}
            if all(x and x["result"] in OK for x in st.values()):
                break
            if any(x and x["result"] in TRIGGER for x in st.values()):      # a verified trigger: the PAIR runs again
                if n >= MAX_ATTEMPTS:
                    print("slot %d: %d attempts without a complete pair; stopped (the journal says why)" % (slot, n), flush=True)
                    break
                for b in builds:                                        # say so on the side that was fine, after the trigger's row
                    x = st[b]
                    if x and x["result"] in OK and not x["paired"]:
                        r = pair[b]
                        jr.append("PAIRED_RERUN", r["slot"], r["cell"], r["i"], r["build"], r["run"], n, x["run_id"], "partner build did not complete: the pair is run again")
                n += 1
                st = {b: None for b in builds}
            if a.stop_after and launched >= a.stop_after:
                print("stopped after %d attempts (--stop-after)" % launched, flush=True)
                return 0
            for b in builds:                                             # a build with no attempt n yet runs it
                if st[b] is None:
                    r = pair[b]
                    gf, gerr = guard_pre(out, a.scored)
                    if gerr:                                       # refuse to START: no attempt is reserved, nothing is journaled as a trial
                        print("refusing to start slot %d %s: %s" % (slot, b, gerr), file=sys.stderr)
                        return 3
                    res = run_trial(out, r["run"], n, r, meta, jr, trial_cmd, gf)
                    launched += 1
                    print("slot %d %s %s attempt %d: %s" % (slot, r["cell"], b, n, res), flush=True)
    return aggregate(out, jr, sched, a.scored)


def aggregate(out, jr, sched, scored):
    att = jr.attempts()
    cdir = os.path.join(out, "counted")
    shutil.rmtree(cdir, ignore_errors=True)
    os.makedirs(cdir)
    rings = []
    for r in sched:
        nums = [n for (b, n) in att if b == r["run"]]
        if not nums:
            continue
        # the last attempt of the slot, if it is a good pair
        slot_nums = [n for (b, n) in att if b in {x["run"] for x in sched if x["slot"] == r["slot"]}]
        last = max(slot_nums)
        x = att.get((r["run"], last))
        if x and x["result"] in OK and all(att.get((y["run"], last), {}).get("result") in OK for y in sched if y["slot"] == r["slot"]):
            rid = "%s_a%d" % (r["run"], last)
            adir = os.path.join(out, "attempts", rid)
            for ext in (".ring", ".kcm", ".clock.json"):
                if os.path.exists(os.path.join(adir, rid + ext)):
                    shutil.copy2(os.path.join(adir, rid + ext), os.path.join(cdir, rid + ext))
            rings.append(os.path.join(cdir, rid + ".ring"))
    cmd = [sys.executable, "-I", os.path.join(ROOT, "host", "check.py")] + rings + ["--manifest-dir", cdir, "--journal", jr.path, "--schedule-dir", out,
           "--json", os.path.join(out, "aggregate.json"), "--no-fail-exit"] + (["--scored"] if scored else [])
    with open(os.path.join(out, "aggregate.txt"), "w") as f:
        subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, check=False)
    print("matrix finished %s: %d counted rings, aggregate in %s" % (utc(), len(rings), os.path.join(out, "aggregate.txt")), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
