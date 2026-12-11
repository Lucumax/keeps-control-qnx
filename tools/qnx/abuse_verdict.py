"""The controller-check verdict of tools/qnx/abuse.sh (Q7 item 9: split out so that it is tested).  Usage: abuse_verdict.py CHECK.json"""
import json, sys
j = json.load(open(sys.argv[1]))
need = [("releases", "missed + missing"), ("late commits", "late commits"), ("acceleration", "commits above A_max"),
        ("keep-out", "outside envelope"), ("conflicting records", "conflicting release records"), ("fences", "every FENCE was published"),
        ("door", "zero invalid commands applied"), ("classifier", "the door's own classifier"), ("classifier saw all", "the classifier saw every request"),
        ("sequence", "applied commands carry sequence numbers"), ("cleanup", "after every planner loss")]
by = {l["name"]: l for l in j["lines"]}
bad, out = [], []
for label, pre in need:
    ls = [l for n, l in by.items() if n.startswith(pre)]
    if not ls:                  # Q7 item 9: a check row that is not there is a FAILURE (a renamed or dropped check must not read as a pass)
        out.append("%s: MISSING" % label)
        bad.append(label + "-row-missing")
        continue
    ok = all(l["pass"] for l in ls)
    out.append("%s: %s" % (label, "PASS" if ok else "FAIL"))
    if not ok:
        bad.append(label)
fault = j.get("header_fault", "none")
rs = [l for n, l in by.items() if n.startswith("restart:")]
al = [l for n, l in by.items() if n.startswith("supervisor alert")]
if fault in ("none", None):
    out.append("recovery: no fault observed (nothing to recover from)")
elif rs and rs[0]["pass"]:
    out.append("recovery: %s observed, restarted (restart line PASS)" % fault)
elif al and al[0]["pass"] and j.get("hold_commits_after_fault", 0) > 0:
    out.append("recovery: %s observed, hold declared (alert line PASS, %d HOLD commits recorded), restart NOT completed" % (fault, j["hold_commits_after_fault"]))
else:
    out.append("recovery: FAIL (a %s was observed and neither a restart nor a declared hold)" % fault)
    bad.append("recovery")
print("CONTROLLER CHECKS (by name): " + "; ".join(out))
print("VERDICT " + ("FAIL " + ",".join(bad) if bad else "OK"))
