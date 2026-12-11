#!/bin/bash
# The SPEC section 7 schedule on the running guest (WSL2 side), journaled and resumable (Q6 item 2).  The work is in matrix.py.
#   tools/qnx/matrix.sh OUTDIR [TAG=R] [PERIOD_MS=10] [SCORED=0] [DURATION_S=60]
# OUTDIR must be under private/.  KC_RUNS=N limits every cell to N trials (a smoke test).  Run the same command again to resume.
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$1"
exec python3 -I "$HERE/matrix.py" "$OUT" --tag "${2:-R}" --period-ms "${3:-10}" --scored "${4:-0}" --duration-s "${5:-60}" --runs "${KC_RUNS:-0}"
