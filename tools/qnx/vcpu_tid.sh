#!/bin/bash
# The ONE place that finds the QEMU vCPU thread (Q6 item 10).  Prints "QEMU_PID VCPU_TID" and exits 0, or prints nothing and exits 1.
#   tools/qnx/vcpu_tid.sh
# It asks QEMU itself: `info cpus` on the human monitor socket (image.sh starts QEMU with -monitor unix:$KC_IMAGE_DIR/mon.sock) answers with the
# host thread id of every vCPU ("thread_id=NNN").  There is no guessing by CPU time: a busier helper thread of QEMU (I/O, RCU) must never be
# taken for the vCPU.  The thread must belong to the QEMU process whose pid is returned.  pin_vcpu.sh, hostmon (through KC_VCPU_TID, set by
# run_trial.sh and freeze.sh) and the freeze tests all use this.
ROOT="${KC_BUILD_ROOT:-$HOME/kc}"
IMG="${KC_IMAGE_DIR:-$ROOT/img-kc}"
SOCK="${KC_QEMU_MON:-$IMG/mon.sock}"
PID="$(pgrep -f '^qemu-system-x86_64' | head -1)"
[ -n "$PID" ] && [ -S "$SOCK" ] || exit 1
python3 -I - "$SOCK" "$PID" <<'PY'
import os, re, socket, sys, time
sock, pid = sys.argv[1], sys.argv[2]
s = socket.socket(socket.AF_UNIX)
s.settimeout(3)
try:
    s.connect(sock)
    buf = b""
    t_end = time.time() + 3
    while b"(qemu)" not in buf and time.time() < t_end:       # the banner and the first prompt
        buf += s.recv(4096)
    s.sendall(b"info cpus\n")
    buf = b""
    while buf.count(b"(qemu)") < 1 and time.time() < t_end:
        buf += s.recv(4096)
except OSError:
    sys.exit(1)
tids = [int(x) for x in re.findall(rb"thread_id=(\d+)", buf)]
if len(tids) != 1 or not os.path.isdir("/proc/%s/task/%d" % (pid, tids[0])):
    sys.exit(1)
print(pid, tids[0])
PY
