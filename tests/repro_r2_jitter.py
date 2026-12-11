"""R2 item 2: does an EXACT acceleration test (no timing uncertainty) flag the host simulator's own
stamp jitter?  Counts, per ring, the intervals the checker marks UNCHECKED (accel) with zero
uncertainty (the checker's setting), and for comparison with the R1 rule (1 percent tolerance) and
with a hypothetical 25 us uncertainty.  If the exact test flags 0, the exact option is the one to
use (the brief's rule: carry an uncertainty only if the exact test flags the simulator).  Usage: python -I tests/repro_r2_jitter.py RING [RING ...]
(rings written by hostsim, e.g. results/hostsim/*.ring or build/runs/*.ring).  HOST SIMULATION data."""
import importlib.util
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("kc_check_jit", os.path.join(ROOT, "host", "check.py"))
ck = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ck)

tot = {"intervals": 0, "exact": 0, "pct1": 0, "u25": 0}


def count(cs, cps, period, unc):
    u0 = ck.TIMING_UNC_S
    ck.TIMING_UNC_S = unc
    try:
        return sum(1 for s in ck.keepout_scan(cs, cps, period) if s[5] == "accel")
    finally:
        ck.TIMING_UNC_S = u0


def pct1(cs, cps, period):
    """The R1 rule: |dw|/dt > A_max*1.01 + OM_ERR/dt."""
    n = 0
    for a, b in zip(cs, cs[1:]):
        dt = (b["stamp"] - a["stamp"]) / cps
        if 0 < b["stamp"] - a["stamp"] <= 2 * period and any(
                abs(b["om"][j] - a["om"][j]) / dt > ck.A_MAX * 1.01 + ck.OM_ERR / dt for j in range(2)):
            n += 1
    return n


for path in sys.argv[1:]:
    h, commits, missed, events, srcs = ck.load_ring(path)
    by = {}
    for c in commits:
        by.setdefault(c["id"], c)
    cs = [by[i] for i in sorted(by)]
    e = count(cs, h["cps"], h["period"], 0.0)
    p1 = pct1(cs, h["cps"], h["period"])
    u = count(cs, h["cps"], h["period"], 25e-6)
    n = len(cs) - 1
    print("%-34s intervals %5d   accel-UNCHECKED: exact %d, R1 1 percent rule %d, U = 25 us %d" % (os.path.basename(path), n, e, p1, u))
    tot["intervals"] += n
    tot["exact"] += e
    tot["pct1"] += p1
    tot["u25"] += u
print("TOTAL intervals %d: the exact test flags %d (the R1 1 percent rule %d, a 25 us uncertainty %d)" % (tot["intervals"], tot["exact"], tot["pct1"], tot["u25"]))
