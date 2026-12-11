#!/bin/bash
# Pin the QEMU vCPU thread to one host CPU (Q4 item A: a legitimate host-side measure; it needs no privilege).
#   tools/qnx/pin_vcpu.sh [CPU]        CPU defaults to $KC_PIN_CPU, else 3; "off" does nothing
# The vCPU thread is the one QEMU names itself (tools/qnx/vcpu_tid.sh, Q6 item 10), never a guess by CPU time.  Prints one line.
CPU="${1:-${KC_PIN_CPU:-3}}"
[ "$CPU" = off ] && { echo "vcpu pinning: off"; exit 0; }
HERE="$(cd "$(dirname "$0")" && pwd)"
read -r P T < <("$HERE/vcpu_tid.sh")
[ -n "$T" ] || { echo "vcpu pinning: could not find the vCPU thread through QEMU's monitor"; exit 1; }
taskset -cp "$CPU" "$T" >/dev/null && echo "vcpu pinning: thread $T of qemu $P on CPU $CPU"
