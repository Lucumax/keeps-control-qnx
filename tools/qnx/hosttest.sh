#!/bin/bash
# Run the host tests inside WSL (gcc and python3 there), on a copy of the repo on the Linux filesystem:
# the Windows build is blocked by Smart App Control (WinError 4551), which is not worked around.
#   tools/qnx/hosttest.sh [target]      target as for tools/build.py (default: all)
set -e
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
T="${KC_HOSTTEST_DIR:-$HOME/kc/hosttest}"
mkdir -p "$T"
rsync -a --delete --exclude .git --exclude .venv --exclude private --exclude view/node_modules --exclude build "$REPO/" "$T/"
cd "$T"
CC="${CC:-gcc}" python3 -I tools/build.py "${1:-all}"
