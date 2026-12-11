#!/bin/bash
# The `make image run` equivalent for the QNX target (WSL2 Ubuntu side; SPEC section 12, J4).
#
#   tools/qnx/image.sh build     build the binaries with qcc, then (re)build the guest image with them inside
#   tools/qnx/image.sh run       boot the image under QEMU/KVM in the background, wait for ssh
#   tools/qnx/image.sh all       build, then run
#   tools/qnx/image.sh stop      shut the guest down cleanly (shutdown over ssh, then the QEMU monitor)
#
# Needs QNX SDP 8.0 ($QNX_SDP, default ~/qnx800), QEMU with KVM, rsync, and a public key for root's ssh login
# ($KC_SSH_IDENT, default ~/.ssh/id_ed25519.pub; only the PUBLIC key is given to mkqnximage).
# One QEMU instance at a time: `run` refuses to start while another qemu-system is running (set KC_FORCE=1 to
# override).  The image is built in $KC_IMAGE_DIR (default ~/kc/img-kc); nothing in it is committed.
# See docs/BUILD_QNX.md.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
ROOT="${KC_BUILD_ROOT:-$HOME/kc}"
IMG="${KC_IMAGE_DIR:-$ROOT/img-kc}"
SDP="${QNX_SDP:-$HOME/qnx800}"
IDENT="${KC_SSH_IDENT:-$HOME/.ssh/id_ed25519.pub}"
BINS="launcher logd supervisor envelope_rm arm_ctl arm_shared planner faultctl telemetry"
# the image has its own host keys: the loopback ssh does not pin them
export KC_SSH_OPTS="${KC_SSH_OPTS:--o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null}"

do_build() {
  "$HERE/build.sh" "$REPO"
  source "$SDP/qnxsdp-env.sh" >/dev/null 2>&1
  unset MAKEFLAGS
  mkdir -p "$IMG"
  cd "$IMG"
  if [ ! -f local/options ]; then
    mkqnximage --noprompt --type=qemu --arch=x86_64 --cpu=1 --ram=1G --data-size=60 --sys-size=20 \
               --hostname=kc --ssh-ident="$IDENT" >/dev/null
  fi
  mkdir -p local/snippets
  {
    echo "# written by tools/qnx/image.sh: the Keeps Control binaries, on the data partition at /data/kc"
    echo "[uid=0 gid=0 dperms=755 type=dir] kc"
    echo "[uid=0 gid=0 dperms=755 type=dir] kc/bin"
    echo "[uid=0 gid=0 dperms=700 type=dir] kc/runs"
    for b in $BINS; do echo "[uid=0 gid=0 perms=755] kc/bin/$b = $ROOT/src/build-qnx/$b"; done
  } > local/snippets/data_files.custom
  {
    echo "# written by tools/qnx/image.sh (Q4 items 1 and 2): the planner's uid (user1) must have nowhere to write files"
    echo "chmod 755 /data/var/tmp"
    echo "chown root:root /data/home/user1"
    echo "chmod 755 /data/home/user1"
  } > local/snippets/post_start.custom
  # the kernel ceiling (Q4 item 1): procnto -P 11 leaves non-root processes priorities 1 to 10 whatever abilities they hold; root is unaffected
  mkqnximage --noprompt --proc="procnto-smp-instr -P 11" --build
  echo "image: $IMG/output (ifs.bin, disk-qemu.vmdk)"
}

do_run() {
  if pgrep -f "^qemu-system-x86_64" >/dev/null && [ -z "$KC_FORCE" ]; then
    echo "another qemu-system is running; stop it first (tools/qnx/image.sh stop) or set KC_FORCE=1" >&2
    exit 1
  fi
  cd "$IMG/output"
  rm -f "$IMG/serial.sock" "$IMG/mon.sock"
  # Q5 freeze tests, one change at a time (the defaults are the Q4 configuration):
  #   KC_SERIAL_LOG=off   do not write the serial console to a file (the chardev stays, only the logfile goes)
  #   KC_DISK_TMPFS=1     run from a COPY of the disk image kept in /dev/shm, so no guest disk write touches the host's disk
  DISK=disk-qemu.vmdk
  if [ "${KC_DISK_TMPFS:-0}" = 1 ]; then
    # the .vmdk is only a small descriptor that names its extent file (disk-qemu) next to it: copy BOTH, keeping the names
    rm -rf /dev/shm/kc-disk; mkdir -p /dev/shm/kc-disk
    cp -f disk-qemu.vmdk disk-qemu /dev/shm/kc-disk/
    DISK=/dev/shm/kc-disk/disk-qemu.vmdk
    echo "disk image on tmpfs: $DISK (a copy of descriptor and extent; the guest's data is lost when it is removed or the VM restarts)"
  fi
  SLOG="$([ "${KC_SERIAL_LOG:-on}" = off ] && echo "" || echo ",logfile=$IMG/serial.log")"
  # the same flags as the guest used for the probes: 1 vCPU, 1 GB, KVM, user networking with ssh (2222) and the
  # telemetry port (5555) forwarded to the host's loopback, serial console on a socket and logged
  nohup qemu-system-x86_64 -accel "${ACCEL:-kvm}" -smp 1 -cpu "$([ "${ACCEL:-kvm}" = tcg ] && echo max || echo host)" -m 1G \
    -drive file="$DISK",if=ide,id=drv0 \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:5555-:5555 \
    -device virtio-net-pci,netdev=net0,mac=52:54:00:4b:43:01 \
    -display none -kernel ifs.bin -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
    -chardev socket,id=s0,path="$IMG/serial.sock",server=on,wait=off$SLOG -serial chardev:s0 \
    -monitor unix:"$IMG/mon.sock",server=on,wait=off -pidfile "$IMG/qemu.pid" >"$IMG/qemu.out" 2>&1 &
  for i in $(seq 1 90); do
    if ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=3 -o LogLevel=ERROR -p 2222 root@127.0.0.1 'uname -a' 2>/dev/null; then
      ssh -n $KC_SSH_OPTS -o BatchMode=yes -o LogLevel=ERROR -p 2222 root@127.0.0.1 'ls /data/kc/bin'
      echo "guest is up: run a trial with tools/qnx/run_trial.sh (see docs/BUILD_QNX.md)"
      return 0
    fi
    sleep 2
  done
  echo "the guest did not answer on ssh within 3 minutes" >&2
  return 1
}

do_stop() {
  # `shutdown` syncs and halts QNX but leaves the QEMU process up, so the monitor ends it afterwards
  ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=5 -o LogLevel=ERROR -p 2222 root@127.0.0.1 'sync; shutdown' 2>/dev/null || true
  sleep 8
  for m in "$IMG/mon.sock" "$ROOT/mon.sock"; do
    [ -S "$m" ] && python3 -c "
import socket,time
s=socket.socket(socket.AF_UNIX); s.connect('$m'); s.sendall(b'quit\\n'); time.sleep(1)" 2>/dev/null || true
  done
  for i in $(seq 1 15); do pgrep -f "^qemu-system-x86_64" >/dev/null || { echo "guest stopped"; return 0; }; sleep 1; done
  echo "qemu still running" >&2; return 1
}

case "${1:-all}" in
  build) do_build ;;
  run) do_run ;;
  all) do_build; do_run ;;
  stop) do_stop ;;
  *) echo "usage: $0 build|run|all|stop" >&2; exit 2 ;;
esac
