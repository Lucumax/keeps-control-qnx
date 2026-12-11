"""Reproduce the checker findings of external review R1 against ANY checker file.

    python -I tests/repro_r1_checker.py [--checker PATH] [--ring-version 1|2] [--dir DIR]

Against the pre-fix checker (git show d8f12a0:host/check.py > old_check.py) with
--ring-version 1 each line prints DEFECT PRESENT; against host/check.py (ring
version 2, the default) each prints fixed.  Synthetic rings from ringgen.py;
nothing built from target/ or host/ is run.  Findings 1, 2 (no respawn), 3, 4, 5, 6.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ringgen as g

HERE = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser()
ap.add_argument("--checker", default=os.path.join(os.path.dirname(HERE), "host", "check.py"))
ap.add_argument("--ring-version", type=int, default=2)
ap.add_argument("--dir", default=None)
a = ap.parse_args()
D = a.dir or tempfile.mkdtemp(prefix="kc_repro_")
os.makedirs(D, exist_ok=True)
V = a.ring_version


def chk(ring, *extra):
    jp = os.path.join(D, "out.json")
    if os.path.exists(jp):
        os.remove(jp)
    r = subprocess.run([sys.executable, "-I", a.checker, ring, "--json", jp, "--no-fail-exit", *extra],
                       capture_output=True, text=True)
    j = json.load(open(jp)) if os.path.exists(jp) else None
    return j, r.stdout, r.stderr


def verdict(tag, defect, detail):
    print("%-4s %-52s %s   [%s]" % (tag, "", "DEFECT PRESENT" if defect else "fixed", detail))


def path(n):
    return os.path.join(D, n + ".ring")


# F1a: a commit and a MISSED record for one ID cancel the miss
r = g.make_run("control", "R-conf", version=V)
r.missed(100, g.release(100) + 6_000_000)
j, out, _ = chk(r.write(path("f1a")), "--expect", "control")
verdict("F1a", j is not None and "0 missed" in out and j["result"] == "PASS",
        "commit+MISSED for ID 100: result %s, '0 missed' printed: %s" % (j and j["result"], "0 missed" in out))
# F1b: a late duplicate escapes the late count
r = g.make_run("control", "R-dup", version=V)
dup = dict(r.commits()[100])
dup["stamp"] += 3_000_000
r.recs.append(dup)
j, out, _ = chk(r.write(path("f1b")), "--expect", "control")
verdict("F1b", j["ids"]["late"] == 0, "late duplicate of ID 100: late=%d duplicate=%d" % (j["ids"]["late"], j["ids"]["duplicate"]))
# F2: generation-2 RUN commits qualify although the planner was never respawned
r = g.make_run("kill", "R-norespawn", version=V, omit_respawn=True)
j, out, _ = chk(r.write(path("f2")), "--expect", "kill")
verdict("F2", j["result"] == "PASS", "no RESPAWN event: result %s, restart_ms %s" % (j["result"], j["fault_analysis"].get("restart_ms")))
# F3: settling streak across a missing release
base = g.make_run("kill", "R-set0", version=V)
jb, _, _ = chk(base.write(path("f3base")), "--expect", "kill")
r = g.make_run("kill", "R-set1", version=V)
cs = r.commits()
t_f = r.events(g.EV_FAULT_OBS)[0]["stamp"]
brk = [c for c in cs if c["mode"] == g.M_BRAKE and c["stamp"] > t_f]
first = next(c for c in brk if abs(c["om"][0]) < 200)         # first sub-0.02 rad/s commit (units of 1e-4)
victim = first["id"] + 2
r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == victim)]
j, _, _ = chk(r.write(path("f3")), "--expect", "kill")
d = j["fault_analysis"]["settled_ms"] - jb["fault_analysis"]["settled_ms"]
verdict("F3", d < 14.0, "settled %.1f ms vs %.1f ms without the gap (a window spanning the gap must not count)"
        % (j["fault_analysis"]["settled_ms"], jb["fault_analysis"]["settled_ms"]))
# F4a: 0.025 rad/s over a measured 3 ms interval is 8.3 rad/s^2
r = g.make_run("control", "R-acc", version=V)
cs = r.commits()
cs[40]["stamp"] += 2_000_000
cs[41]["om"] = (250, 0)
j, out, _ = chk(r.write(path("f4a")), "--expect", "control")
verdict("F4a", j["result"] == "PASS", "implied 8.3 rad/s^2: result %s, unchecked %d" % (j["result"], j["clearance"]["unchecked"]))
# F4b: speed above 1 rad/s
r = g.make_run("control", "R-fast", version=V, v_peak=1.2)
j, out, _ = chk(r.write(path("f4b")), "--expect", "control")
verdict("F4b", j["result"] == "PASS", "peak 1.2 rad/s: result %s, unchecked %d" % (j["result"], j["clearance"]["unchecked"]))
# F5a: --expect flood on a clean control ring
r = g.make_run("control", "R-noflood", version=V)
j, out, _ = chk(r.write(path("f5a")), "--expect", "flood")
verdict("F5a", j["result"] == "PASS", "control ring scored as flood: result %s" % j["result"])
# F5b: a shared-build hang is held to the recovery lines
r = g.make_run("hang", "R-shhang", version=V, build=g.BUILD_SHARED)
j, out, _ = chk(r.write(path("f5b")), "--expect", "hang")
verdict("F5b", j["result"] == "FAIL", "shared hang (no fence, no restart by design): result %s" % j["result"])
# F5c: four kills pass the 20-kill aggregate; aggregate failure leaves the exit code 0
rings = []
for i in range(4):
    rings.append(g.make_run("kill", "R-k%d" % i, version=V, k_f=200 + i).write(path("f5c%d" % i)))
helptxt = subprocess.run([sys.executable, "-I", a.checker, "--help"], capture_output=True, text=True).stdout
flags = ["--scored"] if "--scored" in helptxt else []
rr = subprocess.run([sys.executable, "-I", a.checker, *rings, *flags], capture_output=True, text=True)
agg = [l for l in rr.stdout.splitlines() if "aggregate" in l]
verdict("F5c", rr.returncode == 0, "4 kills against the 20-kill matrix (%s): exit %d, %s"
        % (" ".join(flags) or "no --scored flag", rr.returncode, agg[0][:80] if agg else "no aggregate line"))
slow = [g.make_run("kill", "R-s%d" % i, version=V, k_f=200 + i, accept2_ms=1200.0).write(path("f5d%d" % i)) for i in range(3)]
rr = subprocess.run([sys.executable, "-I", a.checker, *slow], capture_output=True, text=True)
verdict("F5d", rr.returncode == 0 and '"pass": false' in rr.stdout,
        "median restart over 1.0 s but every trial under 2.0 s: exit %d, aggregate pass false printed: %s"
        % (rr.returncode, '"pass": false' in rr.stdout))
# F6: run ID that spoofs the banner
r = g.make_run("control", "0 missed", version=V)
r.recs = [x for x in r.recs if not (x["kind"] == 0 and x["id"] == 700)]
rp = path("f6")
r.write(rp)
rr = subprocess.run([sys.executable, "-I", a.checker, rp, "--no-fail-exit", "--expect", "control"], capture_output=True, text=True)
verdict("F6", "0 missed" in rr.stdout, "run ID '0 missed' with ID 700 missing: banner contains the phrase: %s, exit %d"
        % ("0 missed" in rr.stdout, rr.returncode))
print("rings in", D)
