"""The Makefile must link every .c file that a test or the simulator pulls in (R2 item 5).
make is not available on the dev laptop, so this reads the Makefile as text: for each
executable rule, every project header the main source includes (target/*.h with a
target/*.c next to it) needs that .c among the rule's prerequisites.  It also checks that
every tests/test_*.c has a rule and that the build.py source lists agree with the Makefile.
Optional argument: another Makefile to test (used to reproduce the R2 defect on the old file)."""
import os
import re
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

mk_path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "Makefile")
print("Makefile sync (%s)" % mk_path)

text = open(mk_path, encoding="utf-8").read().replace("\\\n", " ")
vars_ = {}
for m in re.finditer(r"^([A-Za-z_0-9]+)\s*[:+?]?=\s*(.*)$", text, re.M):
    vars_[m.group(1)] = m.group(2).strip()


def expand(s):
    for _ in range(5):
        s = re.sub(r"\$\(([A-Za-z_0-9]+)\)", lambda m: vars_.get(m.group(1), m.group(0)), s)
    return s


rules = {}
for m in re.finditer(r"^(\S+?):\s*([^\n|]*)(?:\|[^\n]*)?$", text, re.M):
    tgt = expand(m.group(1))
    pre = expand(m.group(2)).split()
    if tgt.startswith("build/") and "%" not in tgt:
        rules[tgt] = pre

check(len(rules) >= 6, "the Makefile has executable rules (%d found)" % len(rules))


def includes(path):
    src = open(os.path.join(ROOT, path), encoding="utf-8").read()
    return re.findall(r'^\s*#\s*include\s+"([^"]+)"', src, re.M)


target_c = {os.path.splitext(f)[0] for f in os.listdir(os.path.join(ROOT, "target")) if f.endswith(".c")}
for tgt, pre in sorted(rules.items()):
    mains = [p for p in pre if p.startswith(("tests/", "host/")) and p.endswith(".c")]
    for mp in mains:
        for inc in includes(mp):
            base = os.path.splitext(os.path.basename(inc))[0]
            if base in target_c:
                need = "target/%s.c" % base
                check(need in pre, "%s: %s includes %s, so the rule must link %s" % (tgt, mp, inc, need))

rule_sources = {p for pre in rules.values() for p in pre}
for f in sorted(os.listdir(os.path.join(ROOT, "tests"))):
    if f.endswith(".c"):
        check("tests/" + f in rule_sources, "tests/%s has a Makefile rule" % f)

# build.py lists the same sources for T1
bp = open(os.path.join(ROOT, "tools", "build.py"), encoding="utf-8").read()
m = re.search(r"T1_SRCS = \[([^\]]*)\]", bp)
t1_py = set(re.findall(r'"([^"]+)"', m.group(1))) if m else set()
t1_mk = set(rules.get("build/t1", []))
check(t1_py == t1_mk, "build.py T1_SRCS equals the Makefile's build/t1 prerequisites (%s vs %s)" % (sorted(t1_py), sorted(t1_mk)))

# every python test build.py runs in `check` is run by the Makefile's check target too
tests_py = set(re.findall(r'"(test_[a-z0-9_]+\.py)"', bp[bp.index("def t_check"):bp.index("def must_fail")]))
tests_py.discard("test_t11_mutation.py")
for t in sorted(tests_py):
    check("tests/" + t in text, "the Makefile's check target runs %s" % t)

sys.exit(finish("Makefile-sync"))
