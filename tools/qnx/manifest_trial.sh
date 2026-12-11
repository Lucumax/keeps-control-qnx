#!/bin/bash
# One trial from a manifest (Q4 item 3), on the running QNX guest, from the WSL2 side.
#   tools/qnx/manifest_trial.sh OUTDIR MANIFEST_FILE [extra launcher args]
# The one manifest file drives the launcher AND the injector (faultctl); its sha256 is put in the ring by the launcher; the
# checker is then run with --manifest on the copied ring.  OUTDIR is under private/ (git-ignored): nothing measured is committed.
set -e
OUT="$1"; MF="$2"; shift 2
HERE="$(cd "$(dirname "$0")" && pwd)"
RUN="$(sed -n 's/^run_id=//p' "$MF")"
FAULT="$(sed -n 's/^fault=//p' "$MF")"
# Q7 item 6: the run id reaches shell text on the guest (as root): only [A-Za-z0-9_], 1 to 31 characters
[[ "$RUN" =~ ^[A-Za-z0-9_]{1,31}$ ]] || { echo "refusing run id '$RUN': it must match [A-Za-z0-9_]{1,31}" >&2; exit 2; }
export KC_TRIAL_SCORED="$(sed -n 's/^scored=//p' "$MF")"
[[ "$FAULT" =~ ^(none|kill|hang|flood)$ ]] || { echo "refusing fault '$FAULT' in the manifest" >&2; exit 2; }
SSH="ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=8 -o LogLevel=ERROR -p ${KC_GUEST_PORT:-2222} root@127.0.0.1"
scp -q $KC_SSH_OPTS -P ${KC_GUEST_PORT:-2222} -o LogLevel=ERROR "$MF" "root@127.0.0.1:/data/kc/$RUN.kcm" </dev/null
if [ "$FAULT" = none ]; then
  "$HERE/run_trial.sh" "$OUT" "$RUN" "--manifest /data/kc/$RUN.kcm $*"
else
  "$HERE/run_trial.sh" "$OUT" "$RUN" "--manifest /data/kc/$RUN.kcm $*" "--manifest /data/kc/$RUN.kcm"
fi
[ "$MF" -ef "$OUT/$RUN.kcm" ] || cp "$MF" "$OUT/$RUN.kcm"
