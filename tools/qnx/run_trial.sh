#!/bin/bash
# One trial on the running QNX guest, from the WSL2 side.
#   tools/qnx/run_trial.sh OUTDIR RUN_ID "LAUNCHER ARGS" ["FAULTCTL ARGS" ...]
# Starts the run with the launcher, then runs each faultctl command given (each one blocks until its
# --at-ms time), waits for logd to finish, and copies RUN_ID.ring and RUN_ID.stats.txt (and the process
# logs) into OUTDIR.  OUTDIR is under private/ (git-ignored): nothing measured on QNX is committed.
set -e
OUT="$1"; RUN="$2"; LARGS="$3"; shift 3
# Q7 item 6: the run id reaches shell text on the guest (as root): only [A-Za-z0-9_], 1 to 31 characters
[[ "$RUN" =~ ^[A-Za-z0-9_]{1,31}$ ]] || { echo "refusing run id '$RUN': it must match [A-Za-z0-9_]{1,31}" >&2; exit 2; }
SSH="ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=8 -o LogLevel=ERROR -p ${KC_GUEST_PORT:-2222} root@127.0.0.1"
mkdir -p "$OUT"
HERE="$(cd "$(dirname "$0")" && pwd)"
# Q4 item A: an independent host-side monitor beside every trial (KC_HOSTMON=0 turns it off).  It sleeps to absolute 1 ms deadlines in WSL
# and logs every late wake-up; the guest clock is calibrated against the host's before and after the run.  Files: RUN.hostmon.log, RUN.calib.txt.
HMPID=""
# the vCPU thread is pinned to one host CPU unless KC_PIN_CPU=off; the result is written into the trial log (stdout)
"$HERE/pin_vcpu.sh" || true
# Q7 item 8: the clock guard.  Before the trial: adjtimex tick, MONOTONIC against RAW, the guest counter, its timer and boot identity are measured
# and judged; outside the limits the trial is REFUSED here (exit 4, nothing started).  KC_CLOCK_GUARD=off is for unscored runs only and is written
# into the trial directory.  matrix.py measures right before it reserves the attempt and passes the file in KC_GUARD_PRE.
GUARD="${KC_CLOCK_GUARD:-on}"
case "$GUARD" in on|off) ;; *) echo "KC_CLOCK_GUARD must be on or off" >&2; exit 2 ;; esac
if [ "$GUARD" = off ]; then
  [ "${KC_TRIAL_SCORED:-0}" = 1 ] && { echo "refusing: KC_CLOCK_GUARD=off in a scored trial" >&2; exit 2; }
  python3 -I "$HERE/clockguard.py" off "$OUT" "$RUN"
  echo "CLOCK GUARD OFF: the times of this trial are not valid (recorded in $OUT/$RUN.clock.json)"
elif [ -n "${KC_GUARD_PRE:-}" ] && [ -s "$KC_GUARD_PRE" ]; then
  cp "$KC_GUARD_PRE" "$OUT/$RUN.clock_pre.json"
else
  python3 -I "$HERE/clockguard.py" pre "$OUT/$RUN.clock_pre.json" || { echo "clock guard: run $RUN REFUSED, nothing was started"; exit 4; }
fi
if [ "${KC_HOSTMON:-1}" = 1 ]; then
  HM="${KC_BUILD_ROOT:-$HOME/kc}/hostmon"
  if [ ! -x "$HM" ] || [ "$HERE/hostmon.c" -nt "$HM" ]; then gcc -O2 -o "$HM" "$HERE/hostmon.c"; fi
  read -r KC_QEMU_PID KC_VCPU_TID < <("$HERE/vcpu_tid.sh") || true
  KC_QEMU_PID="$KC_QEMU_PID" KC_VCPU_TID="$KC_VCPU_TID" "$HM" "$OUT/$RUN.hostmon.log" 2000 &
  HMPID=$!; trap 'kill $HMPID 2>/dev/null || true' EXIT
  python3 -I "$HERE/calib.py" "$OUT/$RUN.calib.txt" 8 || echo "calibration before the run failed"
fi
case "$LARGS" in *--manifest*) RIDARG="" ;; *) RIDARG="--run-id $RUN" ;; esac     # a manifest names the run itself
$SSH "rm -f /data/kc/runs/$RUN.ring /data/kc/runs/$RUN.stats.txt /data/kc/runs/$RUN.done /data/kc/runs/$RUN.failed /data/kc/runs/$RUN.*.log; /data/kc/bin/launcher $RIDARG $LARGS"
for fc in "$@"; do
  $SSH "/data/kc/bin/faultctl $fc" || echo "faultctl '$fc' returned nonzero"
done
# KC_WAIT_S: sit still for that many seconds before the first look at the guest (no ssh login while the trial runs), to test whether
# the host's own polling disturbs the guest
[ -n "${KC_WAIT_S:-}" ] && sleep "$KC_WAIT_S"
for i in $(seq 1 1200); do
  if $SSH "test -f /data/kc/runs/$RUN.done -o -f /data/kc/runs/$RUN.failed" 2>/dev/null; then break; fi
  sleep 1
done
$SSH "test -f /data/kc/runs/$RUN.failed" && { echo "run $RUN: logd could not write the evidence: $($SSH "cat /data/kc/runs/$RUN.failed")"; exit 1; }
$SSH "test -f /data/kc/runs/$RUN.done" || { echo "run $RUN did not finish"; exit 1; }
for e in ring stats.txt done "*.log"; do scp -q $KC_SSH_OPTS -P ${KC_GUEST_PORT:-2222} -o LogLevel=ERROR "root@127.0.0.1:/data/kc/runs/$RUN.$e" "$OUT/" </dev/null; done
# the guest's data partition is small (63 MB): once the evidence is on the host the guest's copies go, or a long schedule fills the disk
[ -s "$OUT/$RUN.ring" ] && [ -f "$OUT/$RUN.done" ] && $SSH "for f in /data/kc/runs/$RUN.*; do case \$f in *.kev) ;; *) rm -f \$f ;; esac; done" || true      # a trace file is the tracer's own and is copied and removed by traced_trial.sh
if [ -n "$HMPID" ]; then
  python3 -I "$HERE/calib.py" "$OUT/$RUN.calib2.txt" 8 || echo "calibration after the run failed"
  kill $HMPID 2>/dev/null; wait $HMPID 2>/dev/null || true
  cat "$OUT/$RUN.calib2.txt" >> "$OUT/$RUN.calib.txt" 2>/dev/null; rm -f "$OUT/$RUN.calib2.txt"
fi
if [ "$GUARD" = on ]; then       # after the trial: the same measurement, then the pre, the post and the ring are bound by run id and sha256
  python3 -I "$HERE/clockguard.py" post "$OUT/$RUN.clock_post.json" || true
  python3 -I "$HERE/clockguard.py" seal "$OUT" "$RUN" || echo "clock guard: could not seal the evidence of run $RUN"
fi
echo "run $RUN copied to $OUT"
