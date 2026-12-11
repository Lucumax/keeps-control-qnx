"""Q7 item 8: the clock guard (tools/qnx/clockguard.py) and the checker's use of its files.  Pure functions on synthetic measurements, and
synthetic rings with fabricated guard files: they prove the arithmetic, the limits and the binding, never a real clock."""
import hashlib
import importlib.util
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
import ringgen as g

D = mkdir("clockguard")
for _f in os.listdir(D):                       # a fresh directory every run: a stale guard file from an earlier run would change the checker's verdict
    os.remove(os.path.join(D, _f))
print("Clock guard tests (synthetic measurements)")
if os.name == "nt":                            # the guard runs in WSL or Linux beside the guest; Windows has no CLOCK_MONOTONIC_RAW
    print("  NOT RUN: needs POSIX clocks (CLOCK_MONOTONIC_RAW)")
    sys.exit(0)
spec = importlib.util.spec_from_file_location("kc_clockguard", os.path.join(ROOT, "tools", "qnx", "clockguard.py"))
sys.path.insert(0, os.path.join(ROOT, "tools", "qnx"))
cg = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cg)

CPS = 2_000_000_000


def sset(t_raw, rate, boot=7, window=3_000_000, cps=CPS, timer_ratio=1.0, c0=10**12):
    """Three samples around host RAW time t_raw: the guest counter ticks `rate` per RAW second, its timer `timer_ratio` of counter seconds."""
    out = []
    for k in range(3):
        w = window + k * 1_000_000
        t1 = t_raw + k * 10**8
        mid = t1 + w / 2
        cyc = int(c0 + (mid * rate / 1e9))
        out.append({"i": k, "t1": t1, "t2": t1 + w, "cycles": cyc, "cps": cps, "gmono": int(cyc / cps * 1e9 * timer_ratio), "boot": boot})
    return out


def meas(rate=CPS, tick=10000, mono_raw=1.0, timer=1.0, boot=7, window=3_000_000, span_s=20):
    t0 = 5_000_000_000
    s0, s1 = sset(t0, rate, boot, window, timer_ratio=timer), sset(t0 + span_s * 10**9, rate, boot, window, timer_ratio=timer)
    raw0, raw1 = t0, t0 + span_s * 10**9 + 3 * 10**8
    m = {"label": "pre", "adjtimex": {"tick": tick, "freq": 0, "status": 0, "offset": 0}, "samples_start": s0, "samples_end": s1,
         "derived": cg.derive(s0, s1, (raw0, 1000, 100), (raw1, 1000 + int((raw1 - raw0) * mono_raw), 100))}
    m["failures"] = cg.judge(m)
    return m


m = meas()
check(m["failures"] == [], "positive control: a guest at its cps, tick 10000, clocks agreeing: every limit holds (%s)" % m["failures"])
check(any("tick" in x for x in meas(tick=10939)["failures"]) and any("tick" in x for x in meas(tick=11000)["failures"]), "tick 10939 and 11000 (the host's observed state) refuse")
check(meas(tick=10010)["failures"] == [] and meas(tick=9990)["failures"] == [], "tick 10000 +/- 10 holds at its edges")
check(any("MONOTONIC" in x for x in meas(mono_raw=1.09)["failures"]), "the host's MONOTONIC running 9 percent fast against RAW refuses")
check(meas(mono_raw=1.0009)["failures"] == [] and any("MONOTONIC" in x for x in meas(mono_raw=1.0011)["failures"]), "0.09 percent holds, 0.11 percent refuses")
check(any("counter runs" in x for x in meas(rate=CPS * 1.002)["failures"]), "a guest counter 0.2 percent off its cps refuses")
check(any("timer" in x for x in meas(timer=1.003)["failures"]), "a guest timer 0.3 percent off its counter refuses")
check(any("could not be measured" in x for x in meas(window=60_000_000, span_s=20)["failures"]), "ssh windows too wide for 0.1 percent over the interval: the guard refuses to guess")
check(meas(window=3_000_000, span_s=20)["derived"]["counter_unc"] < UNC if (UNC := cg.UNC_LIMIT) else False, "20 s with 3 ms windows measures the counter to better than half the limit")
mm = meas()
mm["samples_end"][0]["boot"] = 8
mm["derived"] = cg.derive(mm["samples_start"], mm["samples_end"], (5 * 10**9, 1, 1), (15 * 10**9, 10**10 + 1, 1))
check(any("boot identity" in x for x in cg.judge(mm)), "a changed boot identity inside the measurement refuses")
check(any("adjtimex" in x for x in cg.judge({"adjtimex": None, "derived": m["derived"]})), "an unreadable adjtimex refuses: the host's rate is unknown")
check(any("no guest samples" in x for x in cg.judge({"adjtimex": {"tick": 10000}, "derived": None})), "no guest samples refuse")
d = cg.derive(sset(5 * 10**9, CPS * 1.01), sset(15 * 10**9, CPS * 1.01), (5 * 10**9, 0, 1), (15 * 10**9, 10**10, 1))
check(abs(d["counter_vs_cps"] - 0.01) < 5e-4, "the derived counter deviation is the true 1 percent (%.5f)" % d["counter_vs_cps"])

# ---- seal and the checker
r = g.make_run("control", "Q7-CG", target=True, seed=101)
ring = r.write(os.path.join(D, "Q7-CG.ring"))
sha = hashlib.sha256(open(ring, "rb").read()).hexdigest()
pre, post = meas(), meas()
post["label"] = "post"
for lbl, mm_ in (("pre", pre), ("post", post)):
    json.dump(mm_, open(os.path.join(D, "Q7-CG.clock_%s.json" % lbl), "w"))
# the trial span: pre's end samples to post's start samples
t_gap = 70 * 10**9
for s in post["samples_start"] + post["samples_end"]:
    s["t1"] += t_gap; s["t2"] += t_gap
    s["cycles"] = int(s["cycles"] + t_gap * CPS / 1e9); s["gmono"] = int(s["cycles"] / CPS * 1e9)
json.dump(post, open(os.path.join(D, "Q7-CG.clock_post.json"), "w"))
rec = cg.seal(D, "Q7-CG")
check(rec["ring_sha256"] == sha and rec["run_id"] == "Q7-CG", "seal binds the run id and the ring's sha256")
check(rec["verdict"] == "ok", "a good pre, a good post and a steady counter across the trial seal as ok (%s)" % rec["failures"])


def cli_json(name, extra=()):
    jp = os.path.join(D, name + ".json")
    if os.path.exists(jp):
        os.remove(jp)
    run([PY, "-I", CHECK, ring, "--json", jp, "--no-fail-exit", *extra])
    return json.load(open(jp))


j = cli_json("ok")
check(j["clock"]["mode"] == "on" and j["clock"]["bound"] and j["clock"]["verdict"] == "ok" and j["result"] != "VOID", "the checker finds the guard file, verifies the binding and does not void a good trial")
# bound to the wrong ring bytes
c = json.load(open(os.path.join(D, "Q7-CG.clock.json")))
c["ring_sha256"] = "0" * 64
json.dump(c, open(os.path.join(D, "Q7-CG.clock.json"), "w"))
j = cli_json("unbound")
check(j["clock"]["mode"] == "on" and j["clock"]["bound"] is False, "a guard file whose ring sha256 is another ring's is NOT bound")
c["ring_sha256"] = sha; c["run_id"] = "OTHER"
json.dump(c, open(os.path.join(D, "Q7-CG.clock.json"), "w"))
j = cli_json("otherrun")
check(j["clock"]["bound"] is False, "a guard file for another run id is NOT bound")
# the post measurement outside the limits: VOID by a rule that does not look at the outcome
c["run_id"] = "Q7-CG"; c["verdict"] = "void"; c["failures"] = ["after the trial: adjtimex tick is 10939"]
json.dump(c, open(os.path.join(D, "Q7-CG.clock.json"), "w"))
j = cli_json("void")
check(j["result"] == "VOID" and "clocks were outside their limits" in j["void_reason"] and "10939" in j["void_reason"], "limits broken after the trial: the trial is VOID, with the reason")
# guard off, absent
cg.main(["clockguard", "off", D, "Q7-CG"])
j = cli_json("off")
check(j["clock"]["mode"] == "off" and j["result"] != "VOID", "KC_CLOCK_GUARD=off is recorded in the trial directory (mode off)")
os.remove(os.path.join(D, "Q7-CG.clock.json"))
j = cli_json("absent")
check(j["clock"]["mode"] == "absent", "no guard file: mode absent")
# guard band: a measured rate uncertainty narrows every absolute limit in ms
kr = g.make_run("kill", "Q7-GB", target=True, seed=201)
kp = kr.write(os.path.join(D, "Q7-GB.ring"))
ksha = hashlib.sha256(open(kp, "rb").read()).hexdigest()
jn = os.path.join(D, "gb0.json")
run([PY, "-I", CHECK, kp, "--json", jn, "--expect", "kill", "--no-fail-exit"])
j0 = json.load(open(jn))
ok_lines = {l["name"]: l["pass"] for l in j0["lines"]}
for unc in (0.0, 20.0):
    json.dump({"kind": "kc_clock_guard", "version": 1, "guard": "on", "run_id": "Q7-GB", "ring_sha256": ksha, "verdict": "ok", "failures": [], "rate_dev": 0.0, "rate_unc": unc},
              open(os.path.join(D, "Q7-GB.clock.json"), "w"))
    run([PY, "-I", CHECK, kp, "--json", jn, "--expect", "kill", "--no-fail-exit"])
    jj = json.load(open(jn))
    gbl = {l["name"]: l["pass"] for l in jj["lines"]}
    if unc == 0.0:
        check(gbl == ok_lines and jj["clock"]["guard_band"] == 1.0, "no uncertainty: every line as without clock evidence")
    else:
        check(abs(jj["clock"]["guard_band"] - 21.0) < 1e-9 and any(ok_lines[n] and not gbl[n] for n in ok_lines), "an absurd uncertainty (guard band 21) narrows the absolute ms limits: a passing line fails")
# the scored aggregate needs valid evidence for every row
import test_checker_r2_lib as r2
a = r2.agg(r2.matrix_results())
check(a["scored"], "positive control: rows with bound, ok guard evidence are scored")
rs = r2.matrix_results()
rs[3]["clock"] = {"mode": "off", "bound": True, "verdict": None, "rate_dev": 0, "rate_unc": 0, "guard_band": 1.0}
a = r2.agg(rs)
check(not a["scored"] and any("clock evidence" in p for p in a["problems"]), "a guard-off row in the matrix: UNSCORED")
rs = r2.matrix_results()
rs[5]["clock"] = {"mode": "on", "bound": False, "verdict": "ok", "rate_dev": 0, "rate_unc": 0, "guard_band": 1.0}
a = r2.agg(rs)
check(not a["scored"] and any("clock evidence" in p for p in a["problems"]), "an unbound guard file: UNSCORED")
sys.exit(finish("Clock-guard"))
