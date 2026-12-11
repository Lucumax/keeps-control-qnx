"""Shared helpers for the Python tests.  Standard library only.
Run tests with:  python -I tests/<name>.py   (paths are resolved from this file)."""
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
EXE = ".exe" if os.name == "nt" else ""
HOSTSIM = os.path.join(BUILD, "hostsim" + EXE)
HOSTSIM_WEAK = os.path.join(BUILD, "hostsim_nokeepout" + EXE)
CHECK = os.path.join(ROOT, "host", "check.py")
PY = sys.executable

_failures = []
_checks = 0


def check(cond, msg):
    global _checks
    _checks += 1
    if not cond:
        _failures.append(msg)
        print("  FAIL: " + msg)


def finish(name):
    print("%s: %d checks, %d failed" % (name, _checks, len(_failures)))
    return 1 if _failures else 0


BLOCKED_RC = 77        # build.py reads this as "NOT RUN, blocked by Application Control"


def run(args, **kw):
    try:
        return subprocess.run(args, capture_output=True, text=True, **kw)
    except OSError as e:
        if getattr(e, "winerror", None) == 4551:
            # Windows Smart App Control blocked a freshly built binary.  Never worked around (no
            # rebuild with other flags, no copy, no rename): report NOT RUN and stop this test.
            print("NOT RUN: %s was blocked by Windows Application Control (WinError 4551); not worked around" % args[0])
            sys.exit(BLOCKED_RC)
        raise


def hostsim(exe, out, *extra):
    r = run([exe, "--out", out] + list(extra))
    if r.returncode != 0:
        raise RuntimeError("hostsim failed: " + r.stderr + r.stdout)
    return r


def checker(ring, jpath, *extra):
    """Run host/check.py; return (parsed JSON, stdout, exit code)."""
    r = run([PY, "-I", CHECK, ring, "--json", jpath, "--no-fail-exit"] + list(extra))
    if r.returncode != 0:
        raise RuntimeError("check.py failed: " + r.stderr + r.stdout)
    with open(jpath) as f:
        return json.load(f), r.stdout


def frozen_prereg(period=10, status="FROZEN", name="prereg_frozen.md"):
    """A preregistration file for the tests (Q7 item 2): the machine-readable lines the tools read.  The real file is DRAFT / UNSET."""
    p = os.path.join(mkdir("prereg"), name)
    with open(p, "w", newline="") as f:
        f.write("# test preregistration\n\nPREREG_STATUS: %s\nFROZEN_PERIOD_MS: %s\n" % (status, period))
    return p


def mkdir(*parts):
    p = os.path.join(BUILD, *parts)
    os.makedirs(p, exist_ok=True)
    return p
