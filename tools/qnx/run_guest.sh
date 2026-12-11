#!/bin/bash
# Boot the QNX guest headless. ACCEL=kvm|tcg. Serial console on a unix socket, also logged.
cd ~/kc/vm; ACCEL=${ACCEL:-kvm}; CPU=host; [ $ACCEL = tcg ] && CPU=max
rm -f ~/kc/serial.sock ~/kc/mon.sock
exec qemu-system-x86_64 -accel $ACCEL -smp 1 -cpu $CPU -m 1G -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
 -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=net0,mac=52:54:00:4b:43:01 \
 -display none -kernel output/ifs.bin -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
 -chardev socket,id=s0,path=$HOME/kc/serial.sock,server=on,wait=off,logfile=$HOME/kc/serial.log -serial chardev:s0 \
 -monitor unix:$HOME/kc/mon.sock,server=on,wait=off -pidfile $HOME/kc/qemu.pid
