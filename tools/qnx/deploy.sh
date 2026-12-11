#!/bin/bash
# Copy the built QNX binaries into the running guest (WSL2 Ubuntu side).
#   tools/qnx/deploy.sh            binaries from $KC_BUILD_ROOT/src/build-qnx (default ~/kc/src/build-qnx)
# Guest layout: /data/kc/bin (root, 0755: the planner's uid must be able to execute planner),
#               /data/kc/runs (root, 0700: logs and ring dumps; the planner's uid cannot open it).
set -e
ROOT="${KC_BUILD_ROOT:-$HOME/kc}"
B="$ROOT/src/build-qnx"
SSH="ssh -n $KC_SSH_OPTS -o BatchMode=yes -o ConnectTimeout=8 -o LogLevel=ERROR -p ${KC_GUEST_PORT:-2222} root@127.0.0.1"
$SSH 'mkdir -p /data/kc/bin /data/kc/runs && chmod 755 /data/kc /data/kc/bin && chmod 700 /data/kc/runs'
for f in launcher logd supervisor envelope_rm envelope_rm_mut envelope_rm_mutseq envelope_rm_mutstale arm_shared_mut arm_shared_mutseq arm_shared_mutstale arm_ctl arm_shared planner faultctl telemetry $KC_EXTRA_BINS; do
  [ -f "$B/$f" ] || continue
  scp -q $KC_SSH_OPTS -P ${KC_GUEST_PORT:-2222} -o LogLevel=ERROR "$B/$f" root@127.0.0.1:/data/kc/bin/$f </dev/null
done
$SSH 'chmod 755 /data/kc/bin/*; ls -l /data/kc/bin'
