#!/usr/bin/env python3
"""Build and run the host-side Keeps Control core.  Standard library only.

    python -I tools/build.py <target>      target: host-test | sim | check | mutation | all

  host-test  build and run the C tests T1 (envelope_check, geometry, held-pose
             admission, ingress adapter incl. framing) and T5 (seqlock, frozen
             writer, 12 million-read torn-read stress, stamp width, the 32-bit
             stamp fallback), plus the compile-only stamp type check (host, and
             an LP64 target when the compiler is zig)
  sim        build the host simulation and record the control, kill and hang
             runs into results/hostsim/  (HOST SIMULATION, not QNX)
  check      the independent checker on the recorded runs, T2 detector proof,
             scored kill/hang/flood/freeze runs, checker negative tests, and
             the R1 regression tests on synthetic rings
  mutation   T11: the keep-out mutation row (weakened build vs normal build),
             and the ingress mutants (T1 must FAIL against an adapter that
             skips the sender check, reads past 64 bytes, or forwards a short
             read as a shorter valid message)
  all        everything above, in that order, with a summary

C compiler: $CC if set, else `python -m ziglang cc` when the running python has
ziglang, else the same through the repository's own venv (.venv/Scripts/python or
.venv/bin/python) when that has ziglang (so `python -I tools/build.py all` works
with any python), else cc / gcc / clang from PATH.  No `make` is needed.
"""
import importlib.util
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
RES = os.path.join(ROOT, "results", "hostsim")
EXE = ".exe" if os.name == "nt" else ""
CFLAGS = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Itarget", "-Ihost"]
PY = sys.executable


def venv_python():
    """The repository's own venv interpreter, if there is one (R2 item 5)."""
    for rel in (("Scripts", "python.exe"), ("Scripts", "python"), ("bin", "python"), ("bin", "python3")):
        p = os.path.join(ROOT, ".venv", *rel)
        if os.path.isfile(p):
            return p
    return None


def has_ziglang(py):
    try:
        r = subprocess.run([py, "-c", "import ziglang"], capture_output=True)
    except OSError:
        return False
    return r.returncode == 0


def find_cc():
    if os.environ.get("CC"):
        return os.environ["CC"].split()
    if importlib.util.find_spec("ziglang") is not None:
        return [PY, "-m", "ziglang", "cc"]
    vp = venv_python()
    if vp and os.path.abspath(vp) != os.path.abspath(PY) and has_ziglang(vp):
        return [vp, "-m", "ziglang", "cc"]
    for name in ("cc", "gcc", "clang"):
        p = shutil.which(name)
        if p:
            return [p]
    sys.exit("build.py: no C compiler (set CC, or `pip install ziglang` in .venv, or put cc/gcc/clang on PATH)")


CC = find_cc()
LIBS = [] if os.name == "nt" else ["-lm", "-pthread"]


def sh(args, **kw):
    return subprocess.run(args, cwd=ROOT, **kw)


def compile_(out, srcs, extra=()):
    os.makedirs(BUILD, exist_ok=True)
    cmd = CC + CFLAGS + list(extra) + ["-o", os.path.join("build", out + EXE)] + srcs + LIBS
    r = sh(cmd)
    if r.returncode != 0:
        raise SystemExit("build.py: compile failed: %s" % out)


CORE = ["target/envelope.c", "target/geometry.c", "target/plant.c"]


def build_hostsim():
    compile_("hostsim", ["host/hostsim.c"] + CORE)
    compile_("hostsim_nokeepout", ["host/hostsim.c"] + CORE, ["-DENVELOPE_NO_KEEPOUT"])


T1_SRCS = ["tests/test_t1_envelope.c", "target/envelope.c", "target/geometry.c", "target/ingress.c"]


def build_tests():
    compile_("t1", T1_SRCS)
    compile_("t5", ["tests/test_t5_seqlock.c", "target/plant.c"])
    compile_("t5_stamp32", ["tests/test_t5_stamp32.c"], ["-DKC_MBOX_FORCE_STAMP32"])
    compile_("t12", ["tests/test_q4_manifest.c"])
    T13_SRCS = ["tests/test_q5_classify.c", "target/envelope.c", "target/geometry.c", "target/ingress.c"]
    compile_("t13", T13_SRCS)
    compile_("t13_mutseq", T13_SRCS, ["-DENVELOPE_MUTANT_NO_SEQ_CHECK"])
    compile_("t13_mutstale", T13_SRCS, ["-DENVELOPE_MUTANT_NO_STALE_CHECK"])
    # T14 (Q7 item 1): the real target/door.h with a shim for the QNX headers (tests/shim)
    # (POSIX headers: not built for a Windows target; hosttest.sh runs it in WSL)
    if os.name != "nt":
        compile_("t15", ["tests/test_q7_ring.c"], ["-Itests/shim", "-Wno-unused-function"])
        compile_("t16", ["tests/test_q8_snap.c"], ["-Wno-unused-function"])
        compile_("t14", ["tests/test_q7_door.c", "target/envelope.c", "target/geometry.c", "target/ingress.c"], ["-Itests/shim", "-Wno-unused-function"])


def is_zig():
    return any("ziglang" in c or os.path.basename(c).startswith("zig") for c in CC)


def compile_only(out, src, extra=()):
    os.makedirs(BUILD, exist_ok=True)
    cmd = CC + CFLAGS + list(extra) + ["-c", "-o", os.path.join("build", out), src]
    return sh(cmd).returncode == 0


def stamp_type_checks():
    """R2 item 9: the mailbox stamp type is the type the lock-free macro describes.  Compile-only
    (nothing is run): on the host, and, with zig, for an LP64 target where uint64_t is `unsigned long`
    and ATOMIC_LLONG_LOCK_FREE says nothing about it."""
    ok = compile_only("stamp_type_host.o", "tests/test_stamp_type.c")
    print("  stamp type, host: %s" % ("OK" if ok else "FAILED"))
    if is_zig():
        for tag, extra in (("lp64 (x86_64-linux-gnu, 64-bit stamp)", []),
                           ("lp64, forced 32-bit stamp", ["-DKC_MBOX_FORCE_STAMP32"])):
            good = compile_only("stamp_type_lp64.o", "tests/test_stamp_type.c", ["-target", "x86_64-linux-gnu"] + extra)
            print("  stamp type, %s: %s" % (tag, "OK" if good else "FAILED"))
            ok = ok and good
    else:
        print("  stamp type, LP64 cross check: SKIPPED (needs zig cc for -target; compiler is %s)" % " ".join(CC))
    return ok


def exe(name):
    return os.path.join(BUILD, name + EXE)


BLOCKED_RC = 77          # tests/common.py exits with this when Windows Application Control blocks a binary


def step(name, fn):
    print("\n=== %s ===" % name, flush=True)
    ok = fn()
    label = "OK" if ok is True else ("NOT RUN, blocked by Application Control (not worked around)" if ok is None else "FAILED")
    print("=== %s: %s ===" % (name, label), flush=True)
    return ok


def combine(*xs):
    """False if any part failed, None if none failed but some part could not run, else True."""
    if any(x is False for x in xs):
        return False
    if any(x is None for x in xs):
        return None
    return True


def run_ok(args):
    """True / False, or None when Windows Application Control (Smart App Control) blocks the
    binary.  A blocked binary is never worked around: no rebuild with other flags, no copy, no
    rename; the test is reported NOT RUN."""
    try:
        rc = sh(args).returncode
    except OSError as e:
        if getattr(e, "winerror", None) == 4551:
            print("  NOT RUN: %s was blocked by Application Control (WinError 4551); not worked around" % args[0], flush=True)
            return None
        raise
    if rc == BLOCKED_RC:
        return None
    return rc == 0


def pytest_(name):
    return run_ok([PY, "-I", os.path.join("tests", name)])


def t_host_test():
    build_tests()
    ok1 = run_ok([exe("t1")])
    ok5 = run_ok([exe("t5")])
    ok32 = run_ok([exe("t5_stamp32")])
    ok12 = run_ok([exe("t12")])
    ok13 = run_ok([exe("t13")])
    ok13m = run_ok([exe("t13_mutseq")])
    ok13s = run_ok([exe("t13_mutstale")])
    if os.name == "nt":                         # POSIX headers (tests/shim): tools/qnx/hosttest.sh runs them in WSL
        print("  NOT RUN on Windows: T14, T15, T16 need POSIX headers; run them under WSL2 or Linux", flush=True)
        ok14 = True
    else:
        ok14 = run_ok([exe("t14")]) and run_ok([exe("t15")]) and run_ok([exe("t16")])
    okt = stamp_type_checks()
    return combine(ok1, ok5, ok32, ok12, ok13, ok13m, ok13s, ok14, okt)


RUNS = [
    ("control", ["--fault", "none", "--duration", "12", "--run-id", "HS-control-s1", "--seed", "1"]),
    ("kill", ["--fault", "kill", "--fault-phase", "descent", "--fault-offset-ms", "500", "--duration", "15",
              "--run-id", "HS-kill-s1", "--seed", "1"]),
    ("hang", ["--fault", "hang", "--fault-phase", "lift", "--fault-offset-ms", "400", "--duration", "15",
              "--run-id", "HS-hang-s1", "--seed", "1"]),
]


def t_sim():
    build_hostsim()
    os.makedirs(RES, exist_ok=True)
    oks = []
    for name, args in RUNS:
        ring = os.path.join("results", "hostsim", name + ".ring")
        stats = os.path.join("results", "hostsim", name + ".stats.json")
        oks.append(run_ok([exe("hostsim"), "--out", ring, "--stats", stats] + args))
    return combine(*oks)


def t_check():
    oks = []
    # the offline checker on the recorded runs (HOST SIMULATION)
    for name, _ in RUNS:
        ring = os.path.join("results", "hostsim", name + ".ring")
        js = os.path.join("results", "hostsim", name + ".check.json")
        expect = "control" if name == "control" else name
        if not os.path.exists(ring):                # the sim stage did not write it (on Windows: hostsim blocked by Application Control)
            print("  NOT RUN: the checker on %s, which the sim stage did not write" % ring, flush=True)
            oks.append(None)
            continue
        oks.append(run_ok([PY, "-I", os.path.join("host", "check.py"), ring, "--json", js, "--expect", expect]))
    for t in ("test_makefile_sync.py", "test_checker_r1.py", "test_checker_r2.py", "test_checker_q4.py", "test_checker_q5.py", "test_checker_q6.py", "test_checker_q7.py", "test_clockguard.py", "test_q7_inputs.py", "test_matrix.py", "test_hostcorr.py", "test_hostmon.py", "test_t2_detector.py",
              "test_runs.py", "test_checker_negative.py"):
        oks.append(pytest_(t))
    return combine(*oks)


def must_fail(name, extra):
    """T1 built against a mutant ingress adapter must FAIL (exit non-zero, with failing checks)."""
    compile_(name, T1_SRCS, extra)
    try:
        r = sh([exe(name)], capture_output=True, text=True)
    except OSError as e:
        if getattr(e, "winerror", None) == 4551:
            print("  NOT RUN: %s was blocked by Application Control (WinError 4551); not worked around" % name, flush=True)
            return None
        raise
    failed = [l for l in r.stdout.splitlines() if "FAIL:" in l]
    print("  %s: exit %d, %d failing checks (expected: at least 1)" % (name, r.returncode, len(failed)))
    for l in failed[:4]:
        print("   ", l.strip())
    return r.returncode != 0 and len(failed) > 0


def t_mutation():
    build_hostsim()
    return combine(pytest_("test_t11_mutation.py"),
                   must_fail("t1_mut_nosender", ["-DINGRESS_MUTANT_NO_SENDER_CHECK"]),
                   must_fail("t1_mut_read", ["-DINGRESS_MUTANT_UNBOUNDED_READ"]),
                   must_fail("t1_mut_short", ["-DINGRESS_MUTANT_SHORT_FORWARD"]))


TARGETS = {"host-test": t_host_test, "sim": t_sim, "check": t_check, "mutation": t_mutation}


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in list(TARGETS) + ["all"]:
        print(__doc__)
        return 2
    t = sys.argv[1]
    if t != "all":
        return 0 if step(t, TARGETS[t]) is True else 1
    results = []
    for name in ("host-test", "sim", "check", "mutation"):
        results.append((name, step(name, TARGETS[name])))
    print("\nSUMMARY (HOST SIMULATION, not QNX)")
    for n, ok in results:
        print("  %-10s %s" % (n, "OK" if ok is True else ("NOT RUN (blocked by Application Control)" if ok is None else "FAILED")))
    return 0 if all(ok is True for _, ok in results) else 1


if __name__ == "__main__":
    sys.exit(main())
