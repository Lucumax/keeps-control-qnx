"""The clock guard (Q7 item 8).  Runs in WSL beside every trial.  Standard library only.

The host kernel clock can run up to 10 percent fast while two time sources disagree (adjtimex tick away from 10000), so every guest time
measured against a host time can be off by that much.  The guard measures, BEFORE and AFTER each trial,
  - adjtimex: tick and freq (read only; no privilege needed),
  - the host's CLOCK_MONOTONIC against CLOCK_MONOTONIC_RAW (the rate at which the adjustable clock runs),
  - the guest's counter rate against RAW (over an interval of KC_GUARD_S seconds, default 20, long enough for 0.1 percent: the uncertainty is
    the two best ssh windows over the interval, and the guard refuses if it cannot measure that well),
  - the guest's `cps` (the counter's nominal rate, from the guest) and the guest's own timer (CLOCK_MONOTONIC) against its counter,
  - the guest's boot identity (a rebooted guest has another one).
Limits: tick 10000 +/- 10; MONOTONIC/RAW, guest counter against `cps`, guest timer against counter: each within 0.1 percent.
  guard pre  OUT.json        measure and judge; exit 0, or 3 = REFUSE to start (the reasons are on stdout and in OUT.json)
  guard post OUT.json        the same measurement after the trial (the same limits make the trial VOID, in host/check.py)
  guard seal OUTDIR RUN      bind pre, post and the trial: writes OUTDIR/RUN.clock.json with the run id and the ring's sha256
  guard off  OUTDIR RUN      KC_CLOCK_GUARD=off (unscored runs only): writes OUTDIR/RUN.clock.json saying the guard was off
host/check.py reads RUN.clock.json next to the ring, verifies the binding, and in a scored aggregate requires it."""
import ctypes
import hashlib
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
TICK_NOMINAL, TICK_TOL = 10000, 10
REL_LIMIT = 0.001                 # 0.1 percent
UNC_LIMIT = 0.0005                # the measurement itself must be good to half the limit
RAW = time.CLOCK_MONOTONIC_RAW
MONO = time.CLOCK_MONOTONIC


class Timex(ctypes.Structure):
    _fields_ = [("modes", ctypes.c_uint), ("offset", ctypes.c_long), ("freq", ctypes.c_long), ("maxerror", ctypes.c_long),
                ("esterror", ctypes.c_long), ("status", ctypes.c_int), ("constant", ctypes.c_long), ("precision", ctypes.c_long),
                ("tolerance", ctypes.c_long), ("time_sec", ctypes.c_long), ("time_usec", ctypes.c_long), ("tick", ctypes.c_long),
                ("ppsfreq", ctypes.c_long), ("jitter", ctypes.c_long), ("shift", ctypes.c_int), ("stabil", ctypes.c_long),
                ("jitcnt", ctypes.c_long), ("calcnt", ctypes.c_long), ("errcnt", ctypes.c_long), ("stbcnt", ctypes.c_long),
                ("tai", ctypes.c_int), ("pad", ctypes.c_int * 11)]


def read_adjtimex():
    """Read-only (modes = 0): tick, freq, status.  None if the call is not available (not Linux)."""
    try:
        libc = ctypes.CDLL(None, use_errno=True)
        t = Timex()
        t.modes = 0
        if libc.adjtimex(ctypes.byref(t)) < 0:
            return None
        return {"tick": int(t.tick), "freq": int(t.freq), "status": int(t.status), "offset": int(t.offset)}
    except (OSError, AttributeError):
        return None


def mono_raw_pair():
    a = time.clock_gettime_ns(RAW)
    m = time.clock_gettime_ns(MONO)
    b = time.clock_gettime_ns(RAW)
    return (a + b) // 2, m, b - a


def best(samples):
    return min(samples, key=lambda s: s["t2"] - s["t1"])


def derive(pre_set, post_set, mono0, mono1):
    """From two sample sets of the guest (taken at the start and the end of the interval) and the host's two clocks at both ends: the rates and
    the uncertainty of each.  Pure function (tested without a guest)."""
    a, b = best(pre_set), best(post_set)
    ma, mb = (a["t1"] + a["t2"]) / 2.0, (b["t1"] + b["t2"]) / 2.0
    span = (mb - ma) / 1e9
    wa, wb = (a["t2"] - a["t1"]), (b["t2"] - b["t1"])
    cps = a["cps"]
    counter = (b["cycles"] - a["cycles"]) / span                    # guest counter ticks per RAW second
    unc = (wa + wb) / 1e9 / span                                    # relative: the two windows over the span
    timer = ((b["gmono"] - a["gmono"]) / 1e9) / ((b["cycles"] - a["cycles"]) / float(cps))      # guest timer seconds per counter second (nominal cps)
    raw0, m0, _ = mono0
    raw1, m1, _ = mono1
    mr = (m1 - m0) / float(raw1 - raw0)                             # host MONOTONIC seconds per RAW second
    boots = sorted({s["boot"] for s in pre_set + post_set})
    cpss = sorted({s["cps"] for s in pre_set + post_set})
    return {"span_s": span, "counter_rate": counter, "counter_vs_cps": counter / cps - 1.0, "counter_unc": unc, "cps": cps, "cps_values": cpss,
            "timer_vs_counter": timer - 1.0, "mono_vs_raw": mr - 1.0, "boots": boots}


def judge(m):
    """The failures of one measurement against the limits (empty: all hold).  Pure function."""
    f = []
    adj = m.get("adjtimex")
    if adj is None:
        f.append("adjtimex could not be read: the host's clock rate is unknown")
    elif abs(adj["tick"] - TICK_NOMINAL) > TICK_TOL:
        f.append("adjtimex tick is %d (limit %d +/- %d): the kernel clock is being slewed" % (adj["tick"], TICK_NOMINAL, TICK_TOL))
    d = m.get("derived")
    if not d:
        f.append("no guest samples: the guest's clocks were not measured")
        return f
    if abs(d["mono_vs_raw"]) > REL_LIMIT:
        f.append("host CLOCK_MONOTONIC runs %+.3f%% against CLOCK_MONOTONIC_RAW (limit +/- 0.1%%)" % (d["mono_vs_raw"] * 100))
    if abs(d["counter_vs_cps"]) > REL_LIMIT:
        f.append("the guest counter runs %+.3f%% against its cps over RAW (limit +/- 0.1%%)" % (d["counter_vs_cps"] * 100))
    if abs(d["timer_vs_counter"]) > REL_LIMIT:
        f.append("the guest's timer runs %+.3f%% against its counter (limit +/- 0.1%%)" % (d["timer_vs_counter"] * 100))
    if d["counter_unc"] > UNC_LIMIT:
        f.append("the guest counter's rate could not be measured to 0.1%%: uncertainty %.3f%% (the interval is too short or the ssh windows too wide)" % (d["counter_unc"] * 100))
    if len(d["boots"]) != 1:
        f.append("the guest's boot identity changed during the measurement: %s" % d["boots"])
    if len(d["cps_values"]) != 1:
        f.append("the guest reported more than one cps: %s" % d["cps_values"])
    return f


def measure(label, seconds=None):
    import calib
    secs = float(seconds if seconds is not None else os.environ.get("KC_GUARD_S", "20"))
    adj0 = read_adjtimex()
    mono0 = mono_raw_pair()
    s0 = calib.sample(3, None, 0.05)
    t_end = time.monotonic() + secs
    while time.monotonic() < t_end:
        time.sleep(0.2)
    s1 = calib.sample(3, None, 0.05)
    mono1 = mono_raw_pair()
    adj1 = read_adjtimex()
    m = {"label": label, "raw_ns": mono0[0], "adjtimex": adj1 or adj0, "adjtimex_before": adj0, "samples_start": s0, "samples_end": s1}
    m["derived"] = derive(s0, s1, mono0, mono1) if s0 and s1 else None
    if adj0 and adj1 and abs(adj0["tick"] - adj1["tick"]) > 0:
        m["adjtimex"] = max((adj0, adj1), key=lambda x: abs(x["tick"] - TICK_NOMINAL))
    m["failures"] = judge(m)
    return m


def trial_rate(pre, post):
    """The guest counter's rate against RAW across the whole trial: the end of the pre measurement to the start of the post one."""
    a, b = best(pre["samples_end"]), best(post["samples_start"])
    ma, mb = (a["t1"] + a["t2"]) / 2.0, (b["t1"] + b["t2"]) / 2.0
    span = (mb - ma) / 1e9
    rate = (b["cycles"] - a["cycles"]) / span
    return {"span_s": span, "rate": rate, "vs_cps": rate / a["cps"] - 1.0, "unc": ((a["t2"] - a["t1"]) + (b["t2"] - b["t1"])) / 1e9 / span,
            "boot_equal": a["boot"] == b["boot"], "cps_equal": a["cps"] == b["cps"]}


def seal(outdir, run, ring_path=None):
    ring_path = ring_path or os.path.join(outdir, run + ".ring")
    pre = json.load(open(os.path.join(outdir, run + ".clock_pre.json")))
    post = json.load(open(os.path.join(outdir, run + ".clock_post.json")))
    sha = hashlib.sha256(open(ring_path, "rb").read()).hexdigest()
    tr = trial_rate(pre, post)
    fails = ["before the trial: " + x for x in pre.get("failures", [])] + ["after the trial: " + x for x in post.get("failures", [])]
    if abs(tr["vs_cps"]) > REL_LIMIT:
        fails.append("the guest counter ran %+.3f%% against its cps over the trial (limit +/- 0.1%%)" % (tr["vs_cps"] * 100))
    if tr["unc"] > UNC_LIMIT:
        fails.append("the guest counter's rate over the trial could not be measured to 0.1%%: uncertainty %.3f%%" % (tr["unc"] * 100))
    if not tr["boot_equal"]:
        fails.append("the guest was rebooted between the measurements before and after the trial")
    if not tr["cps_equal"]:
        fails.append("the guest's cps changed between the measurements before and after the trial")
    rec = {"kind": "kc_clock_guard", "version": 1, "guard": "on", "run_id": run, "ring_sha256": sha, "pre": pre, "post": post, "trial": tr,
           "failures": fails, "verdict": "ok" if not fails else "void",
           "rate_dev": tr["vs_cps"], "rate_unc": max(tr["unc"], pre["derived"]["counter_unc"] if pre.get("derived") else 0, post["derived"]["counter_unc"] if post.get("derived") else 0)}
    with open(os.path.join(outdir, run + ".clock.json"), "w") as f:
        json.dump(rec, f, indent=1, sort_keys=True)
    return rec


def main(argv):
    if len(argv) >= 3 and argv[1] in ("pre", "post"):
        m = measure(argv[1])
        json.dump(m, open(argv[2], "w"), indent=1, sort_keys=True)
        for x in m["failures"]:
            print("clock guard (%s): %s" % (argv[1], x))
        if not m["failures"]:
            d = m["derived"]
            print("clock guard (%s): ok (tick %d, host mono/raw %+.4f%%, guest counter/cps %+.4f%% +/- %.4f%%, guest timer %+.4f%%)"
                  % (argv[1], m["adjtimex"]["tick"], d["mono_vs_raw"] * 100, d["counter_vs_cps"] * 100, d["counter_unc"] * 100, d["timer_vs_counter"] * 100))
        return 3 if (m["failures"] and argv[1] == "pre") else 0
    if len(argv) >= 4 and argv[1] == "seal":
        rec = seal(argv[2], argv[3])
        print("clock guard: %s%s" % (rec["verdict"], "" if rec["verdict"] == "ok" else ": " + "; ".join(rec["failures"])))
        return 0
    if len(argv) >= 4 and argv[1] == "off":
        with open(os.path.join(argv[2], argv[3] + ".clock.json"), "w") as f:
            json.dump({"kind": "kc_clock_guard", "version": 1, "guard": "off", "run_id": argv[3],
                       "note": "KC_CLOCK_GUARD=off: no clock evidence; guest times in this trial are not valid; never scored"}, f, indent=1)
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
