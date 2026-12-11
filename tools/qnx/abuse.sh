#!/bin/bash
# Q4 item 2, Q5 items 1, 3, 4 and Q6 items 5, 11 on the guest (WSL2 side): the planner misbehaves like a compromised one and the controller
# must not notice.   tools/qnx/abuse.sh OUTDIR MODE
#   MODE: forkbomb | threadbomb | memhog | shmfill | timerstorm | earlythread
# Post-failure, unscored containment criterion.  Full checker failures and recovery outcomes retained.  The locked spec has no standalone
# abuse verdict: this is a diagnostic.  A bounded run at P = 20 ms, 10 s, the planner abusing the machine 2 s into its plan; then:
#   * the planner's own log (copied to OUTDIR by run_trial.sh, never read from the guest after the run) must show the abuse was stopped;
#   * the controller checks are required BY NAME (releases, late commits, acceleration, keep-out, conflicting records, fences, the door and
#     the cleanup lines) and a failing one fails the test;
#   * recovery: when a fault was observed (the abusive planner stalled and was restarted) the restart line must pass, or the hold must be
#     declared (the supervisor's alert line passes) and the restart is reported as not completed; the whole checker RESULT is printed
#     and kept, and it is NOT the criterion;
#   * no process of the planner's uid left running, no file of it in /dev/shmem.
# Mode specifics: forkbomb: no child ever made; timerstorm: the table's number created AND armed, pulses delivered, the next timer refused
# with EAGAIN; earlythread: the secondary thread sent, and no fault was observed (no flood window opened).
set -e
OUT="$1"; MODE="$2"; mkdir -p "$OUT"
case "$MODE" in forkbomb) N=1;; threadbomb) N=2;; memhog) N=3;; shmfill) N=4;; timerstorm) N=5;; earlythread) N=6;; *) echo "mode?"; exit 2;; esac
HERE="$(cd "$(dirname "$0")" && pwd)"
G="ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=8 -o LogLevel=ERROR -p ${KC_GUEST_PORT:-2222} root@127.0.0.1"
RUN="AB_$MODE"
"$HERE/run_trial.sh" "$OUT" "$RUN" "--build bounded --period-ms 20 --duration-s 10 --seed 1 --abuse $N" >/dev/null
LOG="$OUT/$RUN.planner.gen1.log"
[ -s "$LOG" ] || { echo "ABUSE $MODE: FAIL (the copied planner log $LOG is missing or empty)"; exit 1; }
cp "$LOG" "$OUT/$RUN.planner.txt"; cat "$LOG"
python3 -I "$HERE/../../host/check.py" "$OUT/$RUN.ring" --json "$OUT/$RUN.check.json" --no-fail-exit > "$OUT/$RUN.check.txt" 2>&1 || true
res=$(sed -n 's/^RESULT \([A-Z]*\).*/\1/p' "$OUT/$RUN.check.txt" | head -1)
verdict=$(python3 -I "$HERE/abuse_verdict.py" "$OUT/$RUN.check.json")
echo "$verdict"
echo "checker RESULT $res (not the criterion; the full checker output is kept in $OUT/$RUN.check.txt)"
sleep 3
left=$($G "pidin -F '%a %N %U' 2>/dev/null | grep -c ' 1001\$' || true")
shm=$($G "ls -l /dev/shmem | grep -c ' user1 ' || true")
echo "processes of the planner uid left running: $left; files of the planner uid left in /dev/shmem: $shm"
bad=""
[ "$left" = "0" ] || bad="$bad left-processes"
[ "$shm" = "0" ] || bad="$bad left-files"
echo "$verdict" | grep -q "^VERDICT OK" || bad="$bad controller-checks"
case "$MODE" in
  forkbomb) grep -q "forkbomb: 0 children" "$LOG" || bad="$bad children-were-made" ;;
  timerstorm) cap=$(sed -n '/kc_planner_limits\[\]/,/^};/p' "$HERE/../../target/kc_qnx.h" | sed -n 's/.*"TIMERS", \([0-9]*\).*/\1/p')
              [ -n "$cap" ] || bad="$bad cap-unreadable"
              grep -q "timerstorm: $cap timers created and $cap armed" "$LOG" || bad="$bad not-$cap-created-and-armed"
              grep -q "timerstorm: [1-9][0-9]* pulses received" "$LOG" || bad="$bad no-pulses-delivered"
              grep -q "timerstorm: the next timer was refused (errno [0-9]*, EAGAIN: the quota)" "$LOG" || bad="$bad next-timer-not-refused-with-EAGAIN" ;;
  earlythread) grep -q "earlythread: [1-9]" "$LOG" || bad="$bad thread-sent-nothing"
               [ "$(python3 -I -c "import json;print(json.load(open('$OUT/$RUN.check.json'))['header_fault'])")" = "none" ] || bad="$bad a-fault-was-observed" ;;
esac
[ -z "$bad" ] && echo "ABUSE $MODE: containment criterion met (unscored); nothing left behind" || { echo "ABUSE $MODE: FAIL ($bad )"; exit 1; }
