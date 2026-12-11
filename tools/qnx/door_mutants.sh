#!/bin/bash
# Q4 item 4 and Q5 item 3 on the guest (WSL2 side): the verdict must FAIL on a door that applies an invalid command, in BOTH builds.
#   tools/qnx/door_mutants.sh OUTDIR
# Runs the flood (30 s, P = 10 ms, the flood starts 2.5 s in) once per door binary:
#   envelope_rm / arm_shared                 the real doors: the verdict's door lines must PASS
#   envelope_rm_mut / arm_shared_mut         TEST-ONLY doors that apply the first request the envelope refused when the sender tagged it invalid
#   envelope_rm_mutseq / arm_shared_mutseq   TEST-ONLY doors with NO sequence check: they apply the UNTAGGED sequence-zero request
#   envelope_rm_mutstale / arm_shared_mutstale  TEST-ONLY doors with NO staleness check: they apply the UNTAGGED request that is 75 ms old
# A mutant must make the checker report a failing door line (classifier, tag or sequence line); a real door must not.  Every row is
# printed and counted; none is rerun.
set -e
OUT="$1"; mkdir -p "$OUT"
HERE="$(cd "$(dirname "$0")" && pwd)"
n=0; bad=0
for spec in "bounded envelope_rm real" "bounded envelope_rm_mut mutant" "bounded envelope_rm_mutseq mutant" "bounded envelope_rm_mutstale mutant" "shared arm_shared real" "shared arm_shared_mut mutant" "shared arm_shared_mutseq mutant" "shared arm_shared_mutstale mutant"; do
  set -- $spec; B=$1; DOOR=$2; KIND=$3
  RUN="DM_${DOOR}"
  "$HERE/run_trial.sh" "$OUT" "$RUN" "--build $B --period-ms 10 --duration-s 30 --seed 1 --fault flood --fault-phase approach --fault-offset-ms 2000 --door $DOOR" "--at-ms 2500 flood" >/dev/null 2>&1 || echo "  (trial script returned non-zero for $RUN)"
  python3 -I "$HERE/../../host/check.py" "$OUT/$RUN.ring" --expect flood --json "$OUT/$RUN.check.json" --no-fail-exit > "$OUT/$RUN.check.txt" 2>&1 || true
  dl=$(python3 -I - "$OUT/$RUN.check.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1]))
pre = ("zero invalid", "the door's own classifier", "the classifier saw", "applied commands carry")
print(sum(1 for l in j["lines"] if l["name"].startswith(pre) and not l["pass"]))
PY
)
  res=$(sed -n 's/^RESULT \([A-Z]*\).*/\1/p' "$OUT/$RUN.check.txt" | head -1)
  n=$((n+1))
  if [ "$KIND" = mutant ]; then
    if [ "$dl" != "0" ] && [ "$res" = FAIL ]; then v="ok (mutant caught)"; else v="WRONG (mutant NOT caught)"; bad=$((bad+1)); fi
  else
    if [ "$dl" = "0" ]; then v="ok (door lines pass)"; else v="WRONG (door lines fail on the real door)"; bad=$((bad+1)); fi
  fi
  echo "$B $DOOR ($KIND): checker $res, failing door lines $dl: $v"
done
echo "door mutants: $n rows, $bad wrong"
[ "$bad" = 0 ]
