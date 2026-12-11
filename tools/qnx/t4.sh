#!/bin/bash
# T4 on the guest (WSL2 side): a rogue client under another uid writes a well-formed command to /dev/arm/cmd.
#   tools/qnx/t4.sh OUTDIR
# Pass: every rogue write is refused, the door counts one SENDER reject per write, and nothing the rogue sent
# reached the controller (the run's own checker verdict is unaffected).
set -e
OUT="$1"; mkdir -p "$OUT"
LOG="$OUT/T4_rogue.txt"
"$(dirname "$0")/run_trial.sh" "$OUT" T4 "--build bounded --period-ms 10 --duration-s 8 --seed 1" "--at-ms 1500 rogue" "--at-ms 2500 rogue" "--at-ms 3500 rogue" | tee "$LOG"
n=$(grep "^reject SENDER" "$OUT/T4.stats.txt" | awk '{print $3}')
echo "SENDER rejects counted by the door: $n (rogue writes: 3)"
grep -c "refused" "$LOG" | sed 's/^/rogue clients refused: /'
[ "$n" = "3" ] && grep -q "last sender" "$OUT/T4.stats.txt" && echo "T4 PASS (count)" || { echo "T4 FAIL"; exit 1; }
