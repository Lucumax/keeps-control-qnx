"""T2 detector proof (SPEC section 7), HOST SIMULATION.
A hook omits release 1,000's commit and delays release 2,000's commit by 0.6 P
(past the P/2 deadline, short of the next release).  The independent checker
must report exactly 1 missing, 1 late and 0 others.  A hook-free run of the
same length must report 0 of everything."""
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

d = mkdir("t2")
print("T2 (host simulation): detector proof")

# hooks active
hostsim(HOSTSIM, os.path.join(d, "hook.ring"), "--fault", "none", "--no-jitter", "--duration", "20",
        "--hook-omit", "1000", "--hook-delay", "2000", "--hook-delay-frac", "0.6", "--run-id", "T2-hook")
j, out = checker(os.path.join(d, "hook.ring"), os.path.join(d, "hook.json"), "--expect", "control")
ids = j["ids"]
check(ids["missing"] == 1 and ids["first_missing"] == [1000], "exactly 1 missing, and it is release 1000")
check(ids["late"] == 1 and ids["late_ids"] == [2000], "exactly 1 late, and it is release 2000 (not 1999 or 2001)")
check(ids["missed"] == 0, "0 logged-missed")
check(ids["duplicate"] == 0, "0 duplicate")
check(ids["dropped"] == 0, "0 dropped")
check(ids["early"] == 0 and ids["unexpected"] == 0, "0 early, 0 unexpected IDs")
check(j["clearance"]["unchecked"] == 0, "the 2 P gap around the omitted commit is still checked (not over 2 P)")
check(abs(ids["max_lateness_ms"] - 3.0) < 0.01, "the delayed commit is 0.6 P = 3.000 ms late")
check(ids["k"] == 1, "k = 1")
check("0 missed" not in out, "the checker does not print '0 missed' when k = 1")
check("missed releases 1 of 4000" in out, "summary line says: missed releases 1 of 4000")

# the assertions are sensitive to WHICH release is delayed (R1 finding 10): delay 1999 instead of 2000
hostsim(HOSTSIM, os.path.join(d, "off1.ring"), "--fault", "none", "--no-jitter", "--duration", "20",
        "--hook-omit", "1000", "--hook-delay", "1999", "--hook-delay-frac", "0.6", "--run-id", "T2-off1")
j1, _ = checker(os.path.join(d, "off1.ring"), os.path.join(d, "off1.json"), "--expect", "control")
check(j1["ids"]["late"] == 1 and j1["ids"]["late_ids"] == [1999] and j1["ids"]["late_ids"] != [2000],
      "delaying 1999 reports late ID 1999: the late-ID assertion would have failed")
hostsim(HOSTSIM, os.path.join(d, "off2.ring"), "--fault", "none", "--no-jitter", "--duration", "20",
        "--hook-omit", "1001", "--hook-delay", "2000", "--hook-delay-frac", "0.6", "--run-id", "T2-off2")
j2, _ = checker(os.path.join(d, "off2.ring"), os.path.join(d, "off2.json"), "--expect", "control")
check(j2["ids"]["first_missing"] == [1001] and j2["ids"]["first_missing"] != [1000],
      "omitting 1001 reports missing ID 1001: the missing-ID assertion would have failed")

# hook-free control of the detector
hostsim(HOSTSIM, os.path.join(d, "clean.ring"), "--fault", "none", "--no-jitter", "--duration", "20", "--run-id", "T2-clean")
j, out = checker(os.path.join(d, "clean.ring"), os.path.join(d, "clean.json"), "--expect", "control")
ids = j["ids"]
check(ids["missing"] == 0 and ids["late"] == 0 and ids["missed"] == 0 and ids["duplicate"] == 0 and ids["dropped"] == 0,
      "hook-free run: 0 of everything")
check("0 missed" in out, "hook-free run prints '0 missed' (k = 0)")

# a late commit just under P/2 is NOT late, just over is
hostsim(HOSTSIM, os.path.join(d, "edge.ring"), "--fault", "none", "--no-jitter", "--duration", "5",
        "--hook-delay", "300", "--hook-delay-frac", "0.49")
j, _ = checker(os.path.join(d, "edge.ring"), os.path.join(d, "edge.json"), "--expect", "control")
check(j["ids"]["late"] == 0, "0.49 P is not late")
hostsim(HOSTSIM, os.path.join(d, "edge2.ring"), "--fault", "none", "--no-jitter", "--duration", "5",
        "--hook-delay", "300", "--hook-delay-frac", "0.51")
j, _ = checker(os.path.join(d, "edge2.ring"), os.path.join(d, "edge2.json"), "--expect", "control")
check(j["ids"]["late"] == 1, "0.51 P is late")

sys.exit(finish("T2"))
