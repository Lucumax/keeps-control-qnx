#!/bin/bash
# Probe 6 / T12 on the guest (WSL2 side): one traced bounded run, then the trace file is copied out.
#   tools/qnx/traced_trial.sh OUTDIR RUN_ID [FAULT] [DURATION_S] [PERIOD_MS]
#     FAULT       none | kill | hang | flood           (default kill)
#     DURATION_S  length of the run in seconds         (default 10; a flood needs at least 30)
#     PERIOD_MS   control period                       (default 10)
# The fault is injected from a manifest (phase and offset below), so the trace can be tied to the injection.  tracelogger runs in
# timed mode for DURATION_S + 8 s, with the kernel-call class switched off to keep the event volume down; the scheduler (thread),
# process and communication classes stay on.  The .kev stays under OUTDIR (private/, git-ignored): the licence (4.6(i), 10.1)
# means raw traces are NOT committed.
set -e
OUT="$1"; RUN="$2"; FAULT="${3:-kill}"; DUR="${4:-10}"; PER="${5:-10}"
# Q7 item 6: the run id reaches shell text on the guest (as root): only [A-Za-z0-9_], 1 to 31 characters
[[ "$RUN" =~ ^[A-Za-z0-9_]{1,31}$ ]] || { echo "refusing run id '$RUN': it must match [A-Za-z0-9_]{1,31}" >&2; exit 2; }
[[ "$DUR" =~ ^[0-9]{1,4}$ && "$PER" =~ ^[0-9]{1,3}$ ]] || { echo "refusing duration '$DUR' or period '$PER': whole numbers only" >&2; exit 2; }
mkdir -p "$OUT"
case "$FAULT" in
  none) PHASE=approach; OFF=0 ;;
  kill) PHASE=descent; OFF=500 ;;
  hang) PHASE=lift; OFF=400 ;;
  flood) PHASE=approach; OFF=1500 ;;
  *) echo "FAULT must be none, kill, hang or flood" >&2; exit 2 ;;
esac
MF="$OUT/$RUN.kcm"
cat > "$MF" <<EOT
kcm 1
run_id=$RUN
build=bounded
period_ms=$PER
duration_s=$DUR
seed=1
plan=builtin
fault=$FAULT
phase=$PHASE
offset_ms=$OFF
scored=0
EOT
G="ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=8 -o LogLevel=ERROR -p ${KC_GUEST_PORT:-2222} root@127.0.0.1"
$G "rm -f /data/kc/runs/$RUN.*; (tracelogger -s $((DUR + 8)) -F 1 -f /data/kc/runs/$RUN.kev </dev/null >/dev/null 2>&1 &)"
sleep 1
"$(dirname "$0")/manifest_trial.sh" "$OUT" "$MF"
sleep 9
scp -q $KC_SSH_OPTS -P ${KC_GUEST_PORT:-2222} -o LogLevel=ERROR "root@127.0.0.1:/data/kc/runs/$RUN.kev" "$OUT/" </dev/null
ls -l "$OUT/$RUN.kev"
$G "rm -f /data/kc/runs/$RUN.kev"
