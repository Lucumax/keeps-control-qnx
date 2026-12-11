#!/bin/bash
# Make sure nothing of an earlier trial is still running on the guest (Q7 item 4, Q8 item 1).  Used by matrix.py before a resume.
#   tools/qnx/guest_quiesce.sh          exit 0: no process started from /data/kc/bin is left (killed and verified); exit 1: one is, or
#                                       the guest could not be listed (a failed listing is NOT a quiet guest)
# Every process whose image is under /data/kc/bin (the launcher, supervisor, controller, door, logger, telemetry, planner, injector)
# gets SIGKILL, up to five rounds, and the list is read again after each round.  A listing counts only if pidin itself succeeded and
# the list shows the system process (procnto): an empty or missing answer proves nothing.
G="ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=8 -o LogLevel=ERROR -p ${KC_GUEST_PORT:-2222} root@127.0.0.1"
LIST='all=$(pidin -F "%a %N") || { echo QUIESCE-PIDIN-FAILED; exit 0; }; echo "$all" | grep -q procnto || { echo QUIESCE-PIDIN-EMPTY; exit 0; }; echo "$all" | grep " /data/kc/bin/" | grep -v grep; echo QUIESCE-END'
for round in 1 2 3 4 5; do
  out="$($G "$LIST" 2>/dev/null)"
  case "$out" in *QUIESCE-PIDIN-*) echo "the guest's process list could not be read: nothing is verified"; exit 1 ;; esac
  case "$out" in *QUIESCE-END) ;; *) echo "the guest did not answer: nothing is verified"; exit 1 ;; esac    # an unreachable guest is NOT a quiet one
  left="$(echo "$out" | grep -v QUIESCE-END)"
  [ -z "$left" ] && { echo "guest quiet after $((round - 1)) kill round(s)"; exit 0; }
  pids="$(echo "$left" | awk '{print $1}' | tr '\n' ' ')"
  $G "kill -9 $pids" >/dev/null 2>&1 || true
  sleep 1
done
echo "still running on the guest: $left"
exit 1
