"""The trial schedule of SPEC section 7 (Q5 item 2, Q6 item 2).  Standard library only; runs anywhere.

    python3 -I tools/qnx/schedule.py OUTDIR [--period-ms 10] [--duration-s 60] [--tag R] [--scored 0|1] [--runs N]
        writes OUTDIR/schedule.tsv (the slots, in RUN ORDER) and OUTDIR/schedule.meta (the parameters).  No manifest is written here.
    python3 -I tools/qnx/schedule.py OUTDIR --emit BASE_RUN_ID --attempt N --into DIR
        writes DIR/BASE_RUN_ID_aN.kcm, the manifest (target/kc_manifest.h format) of attempt N of that trial.

The schedule, per build: control 10; kill 20, 5 per phase (trial i uses phase (i-1) mod 4); hang 10, the phases in rotation; flood 10,
the flood starting 2.1 to 7.9 s into the run (offset 1600 to 7400 ms after the first command of the approach waypoint, which is composed
0.5 s into the run).  The same (seed, plan, fault, phase, offset) is used for both builds.  Seeds: control 101.., kill 201.., hang 301..,
flood 401...  The offset is a function of the seed ALONE and never of the attempt: a trial that is run again (void, interrupted) is run
again with the same seed, phase and offset, and its partner in the other build with it (the pair).  The order of the slots is a seeded
shuffle, so a drift of the host over the hours does not line up with one cell; within a slot the bounded build runs first.
`--runs N` writes only the first N trials of every cell (a smoke test).  host/check.py imports this file for the schedule's seeds,
phases and offsets, so there is exactly one definition of them.
"""
import argparse
import math
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
PREREG = os.path.join(ROOT, "results", "PREREGISTRATION.md")
PHASES = ["approach", "descent", "lift", "carry"]
SPEC = {"control": 10, "kill": 20, "hang": 10, "flood": 10}
SEED0 = {"control": 100, "kill": 200, "hang": 300, "flood": 400}
FAULT = {"control": "none", "kill": "kill", "hang": "hang", "flood": "flood"}
CELL_OF_FAULT = {v: k for k, v in FAULT.items()}
OFFSET_RANGE_MS = {"kill": (100, 350), "hang": (100, 350), "flood": (1600, 7400)}


def prereg_frozen(path=None):
    """Q7 item 2.  Returns (frozen_period_ms, "") when the preregistration says `PREREG_STATUS: FROZEN` and `FROZEN_PERIOD_MS: n` (each exactly
    once, at the start of a line, n a whole number of milliseconds from 1 to 100); otherwise (None, why).  Only the maintainer freezes it."""
    path = path or PREREG
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as e:
        return None, "the preregistration cannot be read (%s)" % e
    st = [m.group(1) for m in re.finditer(r"(?m)^PREREG_STATUS:[ \t]*(\S*)[ \t]*$", text)]
    pe = [m.group(1) for m in re.finditer(r"(?m)^FROZEN_PERIOD_MS:[ \t]*(\S*)[ \t]*$", text)]
    if len(st) != 1 or len(pe) != 1:
        return None, "the preregistration needs exactly one PREREG_STATUS line and one FROZEN_PERIOD_MS line"
    if st[0] != "FROZEN":
        return None, "the preregistration is %s, not FROZEN" % (st[0] or "empty")
    if not re.fullmatch(r"[0-9]{1,3}", pe[0]) or not 1 <= int(pe[0]) <= 100:
        return None, "FROZEN_PERIOD_MS is %r, not a whole number of milliseconds from 1 to 100" % pe[0]
    return int(pe[0]), ""


TAG_RE = re.compile(r"[A-Za-z0-9]{1,12}")
RUNID_RE = re.compile(r"[A-Za-z0-9_]{1,31}")


def check_args(tag, period_ms, duration_s, runs):
    """Q7 item 6: the tag, period, duration and run count end up in file names and in shell text on the guest.  Parsed as numbers and
    range-checked here, once; returns (tag, period_ms text, duration_s text, runs) in a normal form or raises SystemExit(2)."""
    def bad(msg):
        print("schedule: %s" % msg, file=sys.stderr)
        raise SystemExit(2)
    if not TAG_RE.fullmatch(str(tag)):
        bad("the tag %r must match [A-Za-z0-9]{1,12}" % (tag,))
    try:
        p = float(period_ms)
        d = float(duration_s)
    except (TypeError, ValueError):
        bad("period %r and duration %r must be numbers" % (period_ms, duration_s))
    if not (math.isfinite(p) and math.isfinite(d)) or p != int(p) or not 1 <= p <= 100:
        bad("the period %r must be a whole number of milliseconds from 1 to 100" % (period_ms,))
    if not 1 <= d <= 3600 or d * 10 != int(d * 10):
        bad("the duration %r must be from 1 to 3600 seconds in steps of 0.1" % (duration_s,))
    if not isinstance(runs, int) or not 0 <= runs <= max(SPEC.values()):
        bad("runs %r must be a whole number from 0 to %d" % (runs, max(SPEC.values())))
    return str(tag), "%d" % int(p), ("%d" % d) if d == int(d) else ("%.1f" % d), runs


def h32(x):
    x = (x * 2654435761 + 0x9E3779B9) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 2246822519) & 0xFFFFFFFF
    x ^= x >> 13
    x = (x * 3266489917) & 0xFFFFFFFF
    x ^= x >> 16
    return x & 0xFFFFFFFF


def offset_ms(cell, seed):
    """The injection offset of the trial with this seed: a function of the seed alone."""
    if cell not in OFFSET_RANGE_MS:
        return None
    lo, hi = OFFSET_RANGE_MS[cell]
    return lo + h32(seed * 7 + 1000003) % (hi - lo + 1)


def phase_of(cell, seed):
    if cell in ("kill", "hang"):
        return PHASES[(seed - SEED0[cell] - 1) % 4]
    if cell == "flood":
        return "approach"
    return None


def seed_ok(cell, seed):
    return cell in SEED0 and SEED0[cell] + 1 <= seed <= SEED0[cell] + SPEC[cell]


def manifest_text(run_id, build, period_ms, duration_s, seed, cell, scored):
    t = "kcm 1\nrun_id=%s\nbuild=%s\nperiod_ms=%s\nduration_s=%s\nseed=%d\nplan=builtin\nfault=%s\n" % (
        run_id, build, period_ms, duration_s, seed, FAULT[cell])
    if cell != "control":
        t += "phase=%s\noffset_ms=%d\n" % (phase_of(cell, seed), offset_ms(cell, seed))
    return t + "scored=%d\n" % scored


def slots(counts):
    out = [(c, i) for c, n in counts.items() for i in range(1, n + 1)]
    out.sort(key=lambda s: h32(SEED0[s[0]] * 131 + s[1] * 17 + 20261210))      # the seeded shuffle
    return out


def read_rows(outdir):
    rows = []
    with open(os.path.join(outdir, "schedule.tsv")) as f:
        next(f)
        for ln in f:
            p = ln.rstrip("\r\n").split("\t")
            if len(p) == 6:
                rows.append(dict(zip(("slot", "cell", "i", "build", "run", "seed"), p)))
    return rows


def read_meta(outdir):
    m = {}
    with open(os.path.join(outdir, "schedule.meta")) as f:
        for ln in f:
            if "=" in ln:
                k, v = ln.rstrip("\r\n").split("=", 1)
                m[k] = v
    return m


def emit(outdir, base, attempt, into):
    if not RUNID_RE.fullmatch(str(base)) or not isinstance(attempt, int) or not 1 <= attempt <= 9:
        print("schedule: refusing run %r attempt %r" % (base, attempt), file=sys.stderr)
        raise SystemExit(2)
    meta = read_meta(outdir)
    row = next(r for r in read_rows(outdir) if r["run"] == base)
    rid = "%s_a%d" % (base, attempt)
    assert len(rid) <= 31
    os.makedirs(into, exist_ok=True)
    path = os.path.join(into, rid + ".kcm")
    with open(path, "x", newline="") as f:                  # exclusive: a manifest is never overwritten
        f.write(manifest_text(rid, row["build"], meta["period_ms"], meta["duration_s"], int(row["seed"]), row["cell"], int(meta["scored"])))
    return rid, path


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("outdir")
    ap.add_argument("--period-ms", default="10")
    ap.add_argument("--duration-s", default="60")
    ap.add_argument("--tag", default="R")
    ap.add_argument("--scored", type=int, default=0, choices=[0, 1])
    ap.add_argument("--runs", type=int, default=0, help="only the first N trials of every cell (a smoke test); default: the spec's counts")
    ap.add_argument("--emit", metavar="BASE_RUN_ID")
    ap.add_argument("--attempt", type=int, default=1)
    ap.add_argument("--into")
    a = ap.parse_args(argv)
    if a.emit:
        rid, path = emit(a.outdir, a.emit, a.attempt, a.into or a.outdir)
        print(path)
        return 0
    a.tag, a.period_ms, a.duration_s, a.runs = check_args(a.tag, a.period_ms, a.duration_s, a.runs)
    counts = dict(SPEC) if a.runs <= 0 else {c: min(a.runs, n) for c, n in SPEC.items()}
    os.makedirs(a.outdir, exist_ok=True)
    rows = []
    for n, (cell, i) in enumerate(slots(counts), 1):
        seed = SEED0[cell] + i
        for build in ("bounded", "shared"):
            run_id = "%s%s_%s%02d_%s" % (a.tag, a.period_ms, cell[0], i, build[0])
            assert len(run_id) <= 25
            rows.append((n, cell, i, build, run_id, seed))
    # exclusive creation: an existing schedule is never rewritten (the journal's SCHEDULE row covers both files)
    for nm in ("schedule.tsv", "schedule.meta"):
        if os.path.exists(os.path.join(a.outdir, nm)):
            print("schedule: %s exists already: refusing to overwrite it" % os.path.join(a.outdir, nm), file=sys.stderr)
            return 2
    with open(os.path.join(a.outdir, "schedule.tsv"), "x", newline="") as f:
        f.write("slot\tcell\ti\tbuild\trun_id\tseed\n")
        for r in rows:
            f.write("\t".join(str(x) for x in r) + "\n")
    with open(os.path.join(a.outdir, "schedule.meta"), "x", newline="") as f:
        f.write("period_ms=%s\nduration_s=%s\nscored=%d\ntag=%s\nruns=%d\n" % (a.period_ms, a.duration_s, a.scored, a.tag, a.runs))
    print("schedule: %d slots, %d trials (both builds) in %s/schedule.tsv" % (len(rows) // 2, len(rows), a.outdir))
    return 0


if __name__ == "__main__":
    sys.exit(main())
