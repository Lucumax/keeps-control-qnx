"""Q4 item A: the host-gap correlator (tools/qnx/hostcorr.py) on synthetic data.  A guest miss with a host gap is explained, a guest miss
without one is reported, a host gap with no guest event is counted.  SYNTHETIC: proves the arithmetic, not any QNX or host behaviour."""
import importlib.util
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g

D = mkdir("hostcorr")
print("Host-gap correlator tests (synthetic data)")
spec = importlib.util.spec_from_file_location("kc_hostcorr", os.path.join(ROOT, "tools", "qnx", "hostcorr.py"))
hc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hc)

r = g.make_run("control", "HC", target=True)
for k in (300, 700):                                  # two misses: drop the commits, log MISSED
    r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == k)]
    r.missed(k, g.release(k) + g.P)
ring = r.write(os.path.join(D, "hc.ring"))
# guest cycles equal host ns (cps 1e9); guest T0 is host 5.0e9 + 0.5e6 (the calibration window midpoint)
base = 5_000_000_000
calib = os.path.join(D, "calib.txt")
open(calib, "w").write("0 %d %d %d %d\n" % (base, base + 1_000_000, g.T0, g.CPS))
mid = base + 500_000
host = lambda cyc: mid + (cyc - g.T0)
log = os.path.join(D, "host.log")
open(log, "w").write("start %d 0\ngap %d %d\ngap %d %d\nend %d 40000 100000\n" % (
    host(g.T0) - 10**9, host(g.release(300)) + 2_000_000, 30_000,          # overlaps the first miss
    host(g.release(500)), 25_000,                                         # a host gap with no guest event
    host(g.T0) + 10**10))
res = hc.analyse(ring, log, calib)
check(res["guest_events"] == 2 and res["with_host_gap"] == 1 and res["without_host_gap"] == 1, "one miss explained by a host gap, one not")
check(res["unexplained"] == [("missed", 700)], "the unexplained miss is release 700")
check(res["host_gaps_at_least_half_period"] == 2 and res["host_gaps_at_least_half_period_without_guest_event"] == 1, "the host gap near release 500 has no guest event")
check(abs(res["calibration_error_ms"] - 1.0) < 1e-9, "the calibration window is the error bar")
check(res["hostmon_covers_trial"], "the monitor's start and end cover the trial")
open(log, "w").write("start %d 0\nend %d 40000 100000\n" % (host(g.T0) + 5 * 10**6, host(g.T0) + 10**10))
res = hc.analyse(ring, log, calib)
check(not res["hostmon_covers_trial"], "a monitor that started after the trial began does not cover it")
# Q5 item A: a vCPU thread that makes no progress for a CONTINUOUS stretch (the monitor's own 1 ms samples stayed punctual) is a host gap
open(log, "w").write("start %d 0\nvstall %d %d %d S\nend %d 40000 100000\n" % (
    host(g.T0) - 10**9, host(g.release(300)) - 5_000_000, 100_000, 0, host(g.T0) + 10**10))
res = hc.analyse(ring, log, calib)
check(res["with_host_gap"] == 1 and res["without_host_gap"] == 1 and res["unexplained"] == [("missed", 700)],
      "a 100 ms vstall (continuous lack of progress of the vCPU thread) explains the miss it covers and only that one")

# Q7 item 8a: samples from before AND after the trial fit the RATE; a guest counter that runs 1 percent fast against RAW is mapped correctly
cal2 = os.path.join(D, "calib2.txt")
true_rate = g.CPS * 1.01                                    # the guest counter really ticks 1 percent faster than its nominal cps
t_pre, t_post = 5_000_000_000, 5_000_000_000 + 70 * 10**9    # host RAW ns of the two sample sets, 70 s apart
with open(cal2, "w") as f:
    for k in range(3):
        f.write("%d %d %d %d %d 0 1\n" % (k, t_pre + k * 10**8, t_pre + k * 10**8 + 3_000_000 + k * 500_000, int(g.T0 + (t_pre + k * 10**8 + 1_500_000 + k * 250_000) * true_rate / 1e9), g.CPS))
    for k in range(3):
        f.write("%d %d %d %d %d 0 1\n" % (3 + k, t_post + k * 10**8, t_post + k * 10**8 + 4_000_000, int(g.T0 + (t_post + k * 10**8 + 2_000_000) * true_rate / 1e9), g.CPS))
cal = hc.read_calib(cal2)
check(cal["sets"] == 2, "the two sample sets (before and after, more than 2 s apart) are told apart")
check(abs(cal["rate"] / true_rate - 1) < 1e-4, "the fitted rate is the true 1 percent faster one, not the nominal cps (%.6f)" % (cal["rate"] / true_rate))
check(0 < cal["rate_err"] < 1e-4, "the rate uncertainty is the two best windows over the span: %.2e" % cal["rate_err"])
mid_c = int(g.T0 + (t_pre + 35 * 10**9) * true_rate / 1e9)
check(abs(cal["host_ns"](mid_c) - (t_pre + 35 * 10**9)) < 5_000_000, "a guest instant in the middle of the span is mapped to its RAW time within the windows")
one = os.path.join(D, "calib1.txt")
open(one, "w").write("0 %d %d %d %d 0 1\n" % (t_pre, t_pre + 2_000_000, g.T0, g.CPS))
c1 = hc.read_calib(one)
check(c1["sets"] == 1 and c1["rate_err"] == 0.0, "one sample set only: the nominal rate is used and the rate is not claimed to be fitted")
sys.exit(finish("Host-corr"))
