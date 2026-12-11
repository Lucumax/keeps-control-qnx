#!/bin/bash
# Q5 freeze tests (WSL2 side): the reviewer's cheap tests, ONE change at a time, vCPU pinned, a trial count fixed BEFORE the run and all counted.
#   tools/qnx/freeze.sh OUTDIR SETTING [N=10] [DURATION_S=30]
#   SETTING: base | serialoff | tmpfs | both      (base = the Q4 configuration; each other setting changes only what its name says)
# For the setting it restarts the guest (stop, run with KC_SERIAL_LOG / KC_DISK_TMPFS), redeploys the binaries, runs N unscored control
# trials (manifests, pinned, host monitor beside each, the same checker as everywhere) and then runs the guest probe p14_clockcmp for
# 120 s on the idle guest (the guest's ClockCycles against its CLOCK_MONOTONIC over every late wake-up).  Every trial row goes into
# OUTDIR/freeze_SETTING.tsv; none is dropped or rerun.  Output only under private/: counts and times are measured data.
# The caller declares N and the setting list before the first run; do not change N after seeing a result.
set -u
OUT="$1"; SET="$2"; N="${3:-10}"; DUR="${4:-30}"
HERE="$(cd "$(dirname "$0")" && pwd)"
case "$SET" in
  base) export KC_SERIAL_LOG=on KC_DISK_TMPFS=0 ;;
  serialoff) export KC_SERIAL_LOG=off KC_DISK_TMPFS=0 ;;
  tmpfs) export KC_SERIAL_LOG=on KC_DISK_TMPFS=1 ;;
  both) export KC_SERIAL_LOG=off KC_DISK_TMPFS=1 ;;
  *) echo "setting?"; exit 2 ;;
esac
export KC_SSH_OPTS="${KC_SSH_OPTS:--o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null}"
mkdir -p "$OUT"
echo "freeze setting $SET: N=$N trials of ${DUR} s, started $(date -u +%FT%TZ)"
"$HERE/image.sh" stop >/dev/null 2>&1 || true
"$HERE/image.sh" run > "$OUT/freeze_$SET.boot.txt" 2>&1 || { echo "guest did not boot"; exit 1; }
KC_EXTRA_BINS="p14_clockcmp" "$HERE/deploy.sh" > /dev/null 2>&1 || { echo "deploy failed"; exit 1; }
D="$OUT/freeze_$SET"
mkdir -p "$D"
rm -f "$D/summary.tsv"
tag="F${SET:0:2}"
for i in $(seq 1 "$N"); do
  RUN="${tag}_c$i"
  MF="$D/$RUN.kcm"
  printf 'kcm 1\nrun_id=%s\nbuild=bounded\nperiod_ms=10\nduration_s=%s\nseed=%d\nplan=builtin\nfault=none\nscored=0\n' "$RUN" "$DUR" $((500+i)) > "$MF"
  "$HERE/manifest_trial.sh" "$D" "$MF" > "$D/$RUN.trial.log" 2>&1 || echo "  $RUN: trial script failed"
  if [ -f "$D/$RUN.ring" ]; then
    python3 -I "$HERE/../../host/check.py" "$D/$RUN.ring" --manifest "$MF" --expect control --json "$D/$RUN.check.json" --no-fail-exit > "$D/$RUN.check.txt" 2>&1
    res=$(sed -n 's/^RESULT \([A-Z]*\).*/\1/p' "$D/$RUN.check.txt" | head -1)
    missed=$(sed -n 's/^missed releases \([0-9]*\) of.*/\1/p' "$D/$RUN.check.txt" | head -1)
    late=$(sed -n 's/^late commits \([0-9]*\),.*/\1/p' "$D/$RUN.check.txt" | head -1)
    vs=$(grep -c '^vstall' "$D/$RUN.hostmon.log" 2>/dev/null || echo 0)
    gp=$(grep -c '^gap' "$D/$RUN.hostmon.log" 2>/dev/null || echo 0)
  else res=NO_RING; missed=""; late=""; vs=""; gp=""; fi
  printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$RUN" "${res:-UNREADABLE}" "$missed" "$late" "$vs" "$gp" >> "$D/summary.tsv"
done
# the clock comparison, on the idle guest, vCPU pinned, host monitor beside it and calibrated before and after
"$HERE/pin_vcpu.sh" > "$D/clockcmp.pin.txt" || true
HM="${KC_BUILD_ROOT:-$HOME/kc}/hostmon"; [ -x "$HM" ] || gcc -O2 -o "$HM" "$HERE/hostmon.c"
read -r KC_QEMU_PID KC_VCPU_TID < <("$HERE/vcpu_tid.sh") || true
KC_QEMU_PID="$KC_QEMU_PID" KC_VCPU_TID="$KC_VCPU_TID" "$HM" "$D/clockcmp.hostmon.log" 2000 & HMPID=$!
python3 -I "$HERE/calib.py" "$D/clockcmp.calib.txt" 8 || true
ssh -n $KC_SSH_OPTS -o BatchMode=yes -o LogLevel=ERROR -p 2222 root@127.0.0.1 "/data/kc/bin/p14_clockcmp ${KC_CLOCKCMP_S:-120} 2000" > "$D/clockcmp.guest.txt" 2>&1 || echo "clock probe failed"
python3 -I "$HERE/calib.py" "$D/clockcmp.calib2.txt" 8 || true
kill $HMPID 2>/dev/null; wait $HMPID 2>/dev/null
echo "freeze setting $SET: finished $(date -u +%FT%TZ); rows in $D/summary.tsv (run result, missed, late, host vstall lines, host gap lines)"
