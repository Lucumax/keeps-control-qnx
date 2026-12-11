"""Q5 item A: tools/qnx/hostmon.c sees CONTINUOUS lack of progress of the vCPU thread.  Linux only (it reads /proc and needs gcc): on
another system the test says NOT RUN and succeeds.  A stand-in "QEMU process" burns CPU, idles with 5 ms sleeps, blocks for 100 ms, burns again; hostmon,
told that process is QEMU, must log ONE vstall of about 100 ms in state S, and none for the idle phase before it, although its own 1 ms samples stayed punctual (the
old check, which compared one sample interval with the threshold, could not see this).  Data is from the stand-in, not QNX."""
import os
import shutil
import subprocess
import sys
import tempfile
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *

print("hostmon vCPU stall detection")
if not sys.platform.startswith("linux") or not shutil.which("gcc") or not os.path.isdir("/proc/self/task"):
    print("  NOT RUN: needs Linux with gcc and /proc")
    sys.exit(0)
tmp = tempfile.mkdtemp()
exe = os.path.join(tmp, "hostmon")
r = subprocess.run(["gcc", "-O2", "-o", exe, os.path.join(ROOT, "tools", "qnx", "hostmon.c")], capture_output=True, text=True)
check(r.returncode == 0, "hostmon.c compiles")
if r.returncode == 0:
    code = ("import time\n"
            "t=time.time()\n"
            "while time.time()-t<0.7: time.sleep(0.005)\n"      # an IDLE guest: wakes every 5 ms, is off the CPU in between
            "time.sleep(0.1)\n"                                  # a real 100 ms block
            "t=time.time()\n"
            "while time.time()-t<0.4: pass\n")
    # Timing checks need a quiet host: on a loaded machine (for example with a QEMU guest running in the same VM) the stand-in's 5 ms sleeps
    # and the monitor's own 1 ms sleeps both slip, which says nothing about hostmon.  So measure up to three times and judge the first run in
    # which the monitor's own sleeps stayed punctual; if the host stays busy, the timing checks say NOT RUN instead of failing a clean clone.
    log = os.path.join(tmp, "hm.log")
    for attempt in range(3):
        p = subprocess.Popen([sys.executable, "-c", code])
        time.sleep(0.1)
        env = dict(os.environ, KC_QEMU_PID=str(p.pid), KC_VCPU_TID=str(p.pid))      # a one-thread process: its thread id is its pid
        hm = subprocess.run([exe, log, "2000", "2"], env=env, capture_output=True, text=True)
        p.wait()
        lines = open(log).read().split("\n")
        gaps = [l for l in lines if l.startswith("gap")]
        if len(gaps) <= 3:
            break
    check(lines[0].endswith("vcpu"), "hostmon found the stand-in's thread")
    if len(gaps) <= 3:
        stalls = [l.split() for l in lines if l.startswith("vstall")]
        long_ = [s for s in stalls if 80_000 <= int(s[2]) <= 260_000]
        check(len(long_) == 1, "a real 100 ms block logs exactly one vstall (%d vstall lines in all)" % len(stalls))
        check(len(stalls) == 1, "the idle phase (5 ms sleeps, 0.7 s) logs no vstall at the default 30 ms threshold")
        check(any(s[4] == "S" for s in long_), "its state is S (blocked), not R (waiting for a CPU)")
        check(True, "the monitor's own 1 ms sleeps stayed punctual (host gaps of its own: %d, run %d of 3), so only the vCPU view could see the stall" % (len(gaps), attempt + 1))
    else:
        print("  NOT RUN: the host stayed busy in 3 runs (the monitor's own 1 ms sleeps slipped: %d gaps in the last), so the 4 timing checks cannot be judged here" % len(gaps))
    # Q6 item 10: the monitored thread is the one NAMED to hostmon, not the busiest thread of the process.  A busy helper thread burns CPU the
    # whole time; the named thread is the idle one that blocks for 100 ms.  Following the busiest thread would see no stall.
    code2 = ("import threading, time, sys\n"
             "def helper():\n"
             "    t = time.time()\n"
             "    while time.time() - t < 1.8: pass\n"
             "def vcpu():\n"
             "    print(threading.get_native_id(), flush=True)\n"
             "    t = time.time()\n"
             "    while time.time() - t < 0.6: time.sleep(0.005)\n"
             "    time.sleep(0.1)\n"
             "    t = time.time()\n"
             "    while time.time() - t < 0.4: time.sleep(0.005)\n"
             "threading.Thread(target=helper).start()\n"
             "v = threading.Thread(target=vcpu); v.start(); v.join()\n")
    p2 = subprocess.Popen([sys.executable, "-c", code2], stdout=subprocess.PIPE, text=True)
    tid = p2.stdout.readline().strip()
    log2 = os.path.join(tmp, "hm2.log")
    subprocess.run([exe, log2, "2000", "2"], env=dict(os.environ, KC_QEMU_PID=str(p2.pid), KC_VCPU_TID=tid), capture_output=True, text=True)
    p2.wait()
    st2 = [l.split() for l in open(log2).read().split("\n") if l.startswith("vstall")]
    check(any(80_000 <= int(s[2]) <= 260_000 for s in st2), "the thread named by KC_VCPU_TID is the one watched: its 100 ms block is seen although a busier helper thread exists (%d vstall lines)" % len(st2))
    log3 = os.path.join(tmp, "hm3.log")
    subprocess.run([exe, log3, "2000", "1"], env=dict(os.environ, KC_QEMU_PID=str(os.getpid())), capture_output=True, text=True)
    check(not open(log3).read().split("\n")[0].endswith("vcpu"), "without KC_VCPU_TID there is no guess by CPU time: no vCPU view")
shutil.rmtree(tmp, ignore_errors=True)
sys.exit(finish("Hostmon"))
