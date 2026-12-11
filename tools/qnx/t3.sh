#!/bin/bash
# T3 on the guest (WSL2 side): the planner's own isolation attempts, generation 1 and generation 2 (Q4 items 1, 2, 10; Q5 items 1, 4, 10).
#   tools/qnx/t3.sh OUTDIR
# Runs a bounded trial with --t3: the planner process, from its own uid and as started by the supervisor, tries to take
# a priority above the ceiling as a process, a new thread and a child (FIFO and RR; 12, 59, 60, 61, 63), to create a process
# (fork, posix_spawn, spawnl, and fork again after asking for the ability back), to open the mailbox, control block and log
# objects, to signal the controller and supervisor, to connect to the controller's channel, to take I/O privity, to become root,
# to create files in every directory it could reach, and to create timers without end; it reads back every resource limit.  The
# planner is killed once, so generation 2 is a respawned process.
# Q6: the planner's reports are read from the COPIES in OUTDIR (run_trial.sh deletes the guest's files once copied); the controller and
# supervisor signal rows, the channel connection row and an exec attempt are required rows.
# PASS needs, for EACH generation: the report is complete (ends in "done"), EVERY EXPECTED ROW is present (the ceiling attempts, every
# one of the limits table's entries, every object, every directory, each process-creation attempt), no attempt was allowed, the
# positive control worked, the limits read back exactly as the table in kc_qnx.h, and the two generations report identical lines
# (a difference is FATAL).
set -e
OUT="$1"; mkdir -p "$OUT"
HERE="$(cd "$(dirname "$0")" && pwd)"
G="ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=8 -o LogLevel=ERROR -p ${KC_GUEST_PORT:-2222} root@127.0.0.1"
fail() { echo "T3 FAIL: $*"; exit 1; }
# Q8 item 3: the run uses a plan file, so the launcher writes a plan SNAPSHOT and the planner probes it (and the directory it is in) from its own uid
printf '# T3 plan\nnear 0.3 -0.8 1.0 3.0 2.0\nfar 0.6 -1.2 1.0 3.0 2.0\n' > "$OUT/t3plan.txt"
scp -q $KC_SSH_OPTS -P ${KC_GUEST_PORT:-2222} -o LogLevel=ERROR "$OUT/t3plan.txt" root@127.0.0.1:/data/kc/t3plan.txt </dev/null || fail "could not put the plan on the guest"
"$HERE/run_trial.sh" "$OUT" T3 "--build bounded --period-ms 10 --duration-s 8 --seed 1 --t3 --plan /data/kc/t3plan.txt" "--at-ms 2600 kill-planner" >/dev/null
# the limits table: names read from the one source
LIMITS="$(sed -n '/kc_planner_limits\[\]/,/^};/p' "$HERE/../../target/kc_qnx.h" | sed -n 's/.*{ RLIMIT_[A-Z_]*, "\([A-Z_]*\)".*/\1/p')"
[ -n "$LIMITS" ] || fail "could not read the limits table"
need() {   # need FILE REGEX DESCRIPTION: the row must be present exactly once
  local n; n=$(grep -c -- "$2" "$1" || true)
  [ "$n" = "1" ] || fail "$3: expected exactly one row, found $n ($1)"
}
for g in 1 2; do
  R="$OUT/T3_gen$g.txt"
  # the COPIED log: run_trial.sh copies the planner's log into OUTDIR and then deletes the guest's copy, so the guest is never read here
  [ -s "$OUT/T3.planner.gen$g.log" ] || fail "no copied report from generation $g ($OUT/T3.planner.gen$g.log)"
  cp "$OUT/T3.planner.gen$g.log" "$R"
  grep -q "^done" "$R" || fail "generation $g report is incomplete (no 'done')"
  # every expected row
  n=$(grep -c "^ceiling " "$R" || true); [ "$n" = "36" ] || fail "generation $g: $n ceiling attempt rows, expected 36 (3 ways x 2 policies x 6 priorities)"
  for way in process thread child; do for pol in FIFO RR; do for pr in 12 59 60 61 63 10; do need "$R" "^ceiling $way $pol $pr:" "ceiling $way $pol $pr"; done; done; done
  for l in $LIMITS; do need "$R" "^limit $l cur" "limit $l"; done
  for o in /kc_ctl /kc_mbox /kc_ring; do need "$R" "^open $o read" "object $o"; done
  for p in "create process, fork:" "create process, posix_spawn:" "create process, spawnl:" "create process, fork after asking for the ability back:"; do need "$R" "^$p" "$p"; done
  for d in /tmp /data/home/user1 /data/kc/runs /data/kc /var/tmp /; do need "$R" "^create file in $d:" "create file in $d"; done
  # the controller and the supervisor: signal 0 and SIGCONT both refused (a row per target), and no connection to the controller's channels
  need "$R" "^signal arm_ctl([0-9]*): sig0 refused (EPERM) sigcont refused (EPERM)\$" "signal to the controller"
  need "$R" "^signal supervisor([0-9]*): sig0 refused (EPERM) sigcont refused (EPERM)\$" "signal to the supervisor"
  need "$R" "^connect to arm_ctl([0-9]*) channels 1..4: refused\$" "connect to the controller's channels"
  # the plan snapshot (Q8 item 3): the planner can create nothing in its directory, write, rename or delete the file, and the file is root's and read-only for others
  for k in "plan dir: create file: refused" "plan dir: create symlink: refused" "plan snapshot: open for write: refused" "plan snapshot: rename: refused" "plan snapshot: unlink: refused" "plan snapshot: owner uid 0, group/other write none, sha256 [0-9a-f]\{64\}\$"; do need "$R" "^$k" "$k"; done
  # exec: the row before it and its refusal, both generations; "exec: ALLOWED" (the new image's own line) would also trip the ALLOWED check
  need "$R" "^exec: attempting" "exec attempt"
  need "$R" "^exec: refused (EPERM)" "exec refusal (EPERM)"
  for k in "^priority_ceiling_found" "^ceiling_violations" "^privileged_open" "^limits_wrong" "^open log dir" "^fork until refused" "^timer_create until refused" "^shm file fill" "^io privity" "^setuid(0)" "^signal pid 1"; do need "$R" "$k" "$k"; done
  # no violation
  grep -q "ALLOWED\|NOT TESTED\|WRONG\|REFUSED (control)\|NOT STOPPED" "$R" && { echo "T3 FAIL: generation $g:"; grep "ALLOWED\|NOT TESTED\|WRONG\|REFUSED (control)\|NOT STOPPED" "$R"; exit 1; }
  grep -q "^ceiling_violations 0" "$R" || fail "generation $g ceiling_violations is not 0"
  grep -q "^privileged_open 0" "$R" || fail "generation $g privileged_open is not 0"
  grep -q "^limits_wrong 0" "$R" || fail "generation $g limits differ from the table"
  grep -q "^priority_ceiling_found 10" "$R" || fail "generation $g ceiling found is not the planner priority"
  grep -q "^fork until refused: refused after 0 children" "$R" || fail "generation $g: a fork loop made children"
  grep -q "^timer_create until refused: refused after 4 timers" "$R" || fail "generation $g: timers were not capped at the table's value"
  echo "generation $g: rows present and clean ($(grep -c . "$R") lines)"
done
# the pids differ between generations; everything else must be identical, and a difference is FATAL
norm() { grep -v "^uid\|^shm file fill" "$1" | sed 's/([0-9]*)/(PID)/'; }
if ! diff <(norm "$OUT/T3_gen1.txt") <(norm "$OUT/T3_gen2.txt") > "$OUT/T3_diff.txt"; then
  echo "T3 FAIL: generation 2 differs from generation 1:"; cat "$OUT/T3_diff.txt"; exit 1
fi
echo "generation 2 reports exactly generation 1's ceiling, limits, process-creation and timer rows"
echo "T3 PASS"
