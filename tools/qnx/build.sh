#!/bin/bash
# Build the QNX target binaries with the QNX SDP 8.0 compiler (qcc), inside WSL2 Ubuntu.
#   tools/qnx/build.sh [REPO_DIR]        REPO_DIR defaults to the repo this script is in
# The repo path may contain a space, which make cannot handle, so the sources are copied to
# $KC_BUILD_ROOT/src (default ~/kc/src) and built there.  Output: $KC_BUILD_ROOT/src/build-qnx/.
# Needs: QNX SDP 8.0 at $QNX_SDP (default ~/qnx800), rsync.
set -e
# An argument that is given but empty is refused, not silently replaced by the default.
if [ "$#" -ge 1 ] && [ -z "$1" ]; then echo "build.sh: the repo path argument is empty" >&2; exit 2; fi
REPO="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
REPO="$(cd "$REPO" 2>/dev/null && pwd -P)" || { echo "build.sh: repo path is not a directory: ${1:-?}" >&2; exit 2; }
ROOT="${KC_BUILD_ROOT:-$HOME/kc}"
SDP="${QNX_SDP:-$HOME/qnx800}"
SRC="$ROOT/src"
# Guard: rsync --delete below overwrites $SRC from $REPO, so refuse a source that is not this project
# (for example / or $HOME) and a build root that would overlap the source.
if [ "$REPO" = "/" ] || [ ! -f "$REPO/target/arm_ctl.c" ] || [ ! -f "$REPO/tools/qnx/build.sh" ]; then
    echo "build.sh: $REPO is not the keeps-control-qnx repo (needs target/arm_ctl.c and tools/qnx/build.sh)" >&2; exit 2
fi
case "$ROOT" in ""|"/") echo "build.sh: KC_BUILD_ROOT must not be empty or /" >&2; exit 2;; esac
mkdir -p "$SRC"
SRC="$(cd "$SRC" && pwd -P)"
case "$SRC/" in "$REPO/"*) echo "build.sh: the build root $SRC is inside the repo $REPO" >&2; exit 2;; esac
case "$REPO/" in "$SRC/"*) echo "build.sh: the repo $REPO is inside the build root $SRC" >&2; exit 2;; esac
rsync -a --delete --exclude .git --exclude build --exclude node_modules --exclude .venv --exclude private --exclude results --exclude view "$REPO/" "$SRC/"
source "$SDP/qnxsdp-env.sh" >/dev/null 2>&1
unset MAKEFLAGS
cd "$SRC"
OUT=build-qnx
mkdir -p $OUT
CC="qcc -Vgcc_ntox86_64"
CF="-std=gnu11 -O2 -Wall -Wextra -Wno-unused-function -Itarget -Ihost"
CORE="target/envelope.c target/geometry.c"
ING="target/ingress.c"
PLANT="target/plant.c"
b() { name=$1; shift; echo "  qcc $name"; $CC $CF -o $OUT/$name "$@" -lm; }
b launcher    target/launcher.c    $CORE
b logd        target/logd.c        $CORE
b supervisor  target/supervisor.c
b envelope_rm target/envelope_rm.c $CORE $ING
b envelope_rm_mut -DINGRESS_MUTANT_ACCEPT_ONE_INVALID target/envelope_rm.c $CORE $ING   # TEST ONLY: a door that applies one invalid command (Q4 item 4)
b envelope_rm_mutseq -DENVELOPE_MUTANT_NO_SEQ_CHECK target/envelope_rm.c $CORE $ING   # TEST ONLY (Q5 item 3): a door with no sequence check
b arm_shared_mut -DKC_SHARED -DINGRESS_MUTANT_ACCEPT_ONE_INVALID target/arm_ctl.c $PLANT $CORE $ING   # TEST ONLY: the shared build's twin of the above
b arm_shared_mutseq -DKC_SHARED -DENVELOPE_MUTANT_NO_SEQ_CHECK target/arm_ctl.c $PLANT $CORE $ING    # TEST ONLY
b envelope_rm_mutstale -DENVELOPE_MUTANT_NO_STALE_CHECK target/envelope_rm.c $CORE $ING   # TEST ONLY (Q6 item 3): a door with no staleness check
b arm_shared_mutstale -DKC_SHARED -DENVELOPE_MUTANT_NO_STALE_CHECK target/arm_ctl.c $PLANT $CORE $ING    # TEST ONLY
b arm_ctl     target/arm_ctl.c     $PLANT
b arm_shared  -DKC_SHARED target/arm_ctl.c $PLANT $CORE $ING
b planner     target/planner.c     $CORE
b faultctl    target/faultctl.c    $CORE
b telemetry   target/telemetry.c -lsocket
$CC $CF -o $OUT/p14_clockcmp probes/p14_clockcmp.c   # Q5 freeze-test probe: the guest's two clocks across a late wake-up
ls -l $OUT
