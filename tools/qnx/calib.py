"""Clock calibration between the WSL host and the QNX guest (Q4 item A, Q7 item 8).  Runs in WSL.
    python3 -I tools/qnx/calib.py OUTFILE [samples]
Asks the guest (faultctl clock, over ssh) for its ClockCycles counter and notes the host's CLOCK_MONOTONIC_RAW before and after each
ask.  RAW is the one host clock that no adjustment (adjtimex, NTP, a time service) can rate-change; every stamp here is RAW (Q7 item 8a).
The guest reading was taken somewhere inside that window; the sample with the SMALLEST window gives the best bound.
Output lines: "sample raw_before_ns raw_after_ns guest_cycles cps guest_mono_ns guest_boot".  The guest counter is the CPU time-stamp counter,
which KVM offsets by a constant, so one pair (host RAW, guest cycles) maps the two axes for the length of a trial; the window width is the
error bar.  Two sets of samples, one before and one after a trial, give the rate as well (tools/qnx/hostcorr.py, tools/qnx/clockguard.py).
guest_mono_ns is the guest's own CLOCK_MONOTONIC read right after the counter (its timer rate against the counter), guest_boot the
syspage boot time (a rebooted guest has another one).  Standard library only."""
import os
import subprocess
import sys
import time

RAW = time.CLOCK_MONOTONIC_RAW


def raw_ns():
    return time.clock_gettime_ns(RAW)


def sample(n, out=None, pause=0.05):
    """Take n samples over one persistent ssh connection.  Returns a list of dicts (also written to `out` when given)."""
    port = os.environ.get("KC_GUEST_PORT", "2222")
    opts = os.environ.get("KC_SSH_OPTS", "").split()
    # one persistent connection (ControlMaster): a fresh ssh costs well over 100 ms, a command over an open one a few ms, and the window is the error bar
    ctl_path = "/tmp/kc-calib-%d.sock" % os.getpid()
    cmd = ["ssh", "-n"] + opts + ["-o", "ControlMaster=auto", "-o", "ControlPath=" + ctl_path, "-o", "ControlPersist=20"] + ["-o", "BatchMode=yes", "-o", "ConnectTimeout=8", "-o", "LogLevel=ERROR", "-p", port,
                                  "root@127.0.0.1", "/data/kc/bin/faultctl clock"]
    subprocess.run(cmd[:-1] + ["true"], capture_output=True)          # open the connection first
    rows = []
    for i in range(n):
        t1 = raw_ns()
        r = subprocess.run(cmd, capture_output=True, text=True)
        t2 = raw_ns()
        parts = r.stdout.split()
        if r.returncode != 0 or len(parts) != 5 or parts[0] != "clock":
            print("calib: sample %d failed: %r %r" % (i, r.stdout, r.stderr), file=sys.stderr)
            continue
        rows.append({"i": i, "t1": t1, "t2": t2, "cycles": int(parts[1]), "cps": int(parts[2]), "gmono": int(parts[3]), "boot": int(parts[4])})
        time.sleep(pause)
    subprocess.run(["ssh", "-O", "exit", "-o", "ControlPath=" + ctl_path, "root@127.0.0.1"], capture_output=True)
    if out:
        with open(out, "w") as f:
            for s in rows:
                f.write("%d %d %d %d %d %d %d\n" % (s["i"], s["t1"], s["t2"], s["cycles"], s["cps"], s["gmono"], s["boot"]))
    return rows


if __name__ == "__main__":
    sample(int(sys.argv[2]) if len(sys.argv) > 2 else 12, sys.argv[1])
