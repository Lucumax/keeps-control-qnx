# Building and running the QNX 8.0 target

This is how to build the Keeps Control target for **QNX 8.0** and run it on a **QEMU x86_64** guest with KVM. It needs your own QNX licence: no QNX header, library, binary or image is in this repo. Everything below is rebuilt from the SDP on the machine that holds the licence.

Everything up to "Not done / known limits" is what you need to build and boot. The author's extra trial tooling is in [TOOLS.md](TOOLS.md) and can be skipped.

Results from the QNX guest (times, counts, pass or fail verdicts, rings, logs, traces) are not published in this repo, because the QNX SDP licence terms do not allow it without BlackBerry's prior written approval. The scripts write them to a local, git-ignored `private/` directory.

## What you need
- QNX Software Development Platform 8.0, installed at `~/qnx800` (or set `QNX_SDP`). The scripts here are bash and expect a Linux host. On Windows the author used WSL2 (Ubuntu 24.04); a Linux host works the same way. Source `~/qnx800/qnxsdp-env.sh` before using the tools (the scripts do this for you).
- Toolchain: the SDP's `qcc`, as `qcc -Vgcc_ntox86_64 -std=gnu11 -O2 -Wall -Wextra`. Link with `-lm`; `telemetry` also needs `-lsocket`. No `-lpthread` (it is in libc).
- Image tool: `mkqnximage` (from the SDP), type `qemu`, architecture `x86_64`, 1 CPU, 1 GB RAM. The boot kernel is `procnto-smp-instr`, the instrumented kernel that `mkqnximage` builds, which kernel trace needs.
- Emulator: QEMU (`qemu-system-x86_64`, version 8.2.2 was used) with KVM, so `/dev/kvm` must exist. Software emulation also starts (`ACCEL=tcg`) but is a convenience for a smoke test only.
- `rsync`, `ssh`, and a public key for root login to the guest (`~/.ssh/id_ed25519.pub`, or set `KC_SSH_IDENT`; only the PUBLIC key goes to `mkqnximage`).

## Build only
From the repo, in a Linux or WSL2 shell:

    tools/qnx/build.sh                 # builds the repo this script is in
    tools/qnx/build.sh /path/to/repo   # or name the repo explicitly

The build root defaults to `~/kc` (set `KC_BUILD_ROOT` to change it). The repo path may contain a space, which `make` cannot handle, so the script rsyncs the sources to `$KC_BUILD_ROOT/src` (default `~/kc/src`) and builds there. Output goes to `$KC_BUILD_ROOT/src/build-qnx/`.

The script refuses to run when the repo argument is given but empty, is not a directory, is `/`, or is not this project (it must contain `target/arm_ctl.c` and `tools/qnx/build.sh`), and when the build root is empty, is `/`, or overlaps the repo. This is because the rsync step deletes files in the build root.

## One command: build, put the binaries in the image, boot it
From the repo, in a WSL2 shell:

    tools/qnx/image.sh all          # build + image + boot, waits for ssh
    tools/qnx/image.sh stop         # clean shutdown, then the QEMU monitor ends the (halted) process

Parts: `image.sh build` runs `tools/qnx/build.sh`, writes `local/snippets/data_files.custom` in `$KC_IMAGE_DIR` (default `~/kc/img-kc`) so the nine binaries land in `/data/kc/bin` of the data partition, and runs `mkqnximage --build`. `image.sh run` starts QEMU in the background (the default `ACCEL=kvm`):

    qemu-system-x86_64 -accel kvm -smp 1 -cpu host -m 1G \
      -drive file=disk-qemu.vmdk,if=ide,id=drv0 \
      -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:5555-:5555 \
      -device virtio-net-pci,netdev=net0,mac=52:54:00:4b:43:01 \
      -display none -kernel ifs.bin \
      -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
      -chardev socket,id=s0,path=SERIAL.sock,server=on,wait=off,logfile=SERIAL.log -serial chardev:s0 \
      -monitor unix:MON.sock,server=on,wait=off -pidfile QEMU.pid

Port 2222 is ssh (root, key login; only the PUBLIC key goes to `mkqnximage --ssh-ident`), port 5555 is the 10 Hz telemetry stream. One QEMU at a time. `shutdown` in the guest halts QNX but leaves QEMU running, so the QEMU monitor `quit` command ends it.

Faster loop when only the code changed: `tools/qnx/build.sh && tools/qnx/deploy.sh` copies the binaries into the running guest.

## Running trials (host side, no QNX files needed)
A complete copy-paste sequence for the demo (bounded build, shared build, live page) is in the [README](../README.md#build-and-run-on-qnx-80). The pieces are explained here.
- `tools/qnx/run_trial.sh OUTDIR RUN_ID "LAUNCHER ARGS" ["FAULTCTL ARGS"...]` runs one trial and copies the ring, stats and process logs to `OUTDIR` (use `private/...`). Then `python -I host/check.py OUTDIR/RUN_ID.ring` reads it; the verdict is the checker's, never edited.
- The pieces of a trial: `OUTDIR` is where the copies go, `RUN_ID` names the run (letters, digits, underscore, up to 31 characters), `LAUNCHER ARGS` go to the launcher on the guest, and each optional `FAULTCTL ARGS` string is one command to the fault injector (for example `"--at-ms 6000 kill-planner"`: kill the planner 6 s after the run starts).
- Launcher arguments: `--build bounded|shared --period-ms 5|10|20 --duration-s N --seed N [--fault kill|hang|flood ...] [--t3] [--telemetry-port PORT]`. The period P is a run parameter.
- `tools/qnx/t3.sh OUTDIR` (the planner isolation test, "T3" in the script names: checks what the planner can and cannot do in generations 1 and 2), `tools/qnx/t4.sh OUTDIR` (a second, unauthorised client writing to the door), `tools/qnx/traced_trial.sh OUTDIR RUN_ID` (kill run under `tracelogger`; print with `traceprinter -f OUTDIR/RUN_ID.kev` after `source ~/qnx800/qnxsdp-env.sh`).
- Live page: with a run started with `--telemetry-port 5555`, open `view/index.html?live=http://127.0.0.1:5555/` on the host.

## Design decisions
This section describes what the code sets or asks for. It is not a test result.
- Release timer: an absolute one-shot `CLOCK_MONOTONIC` timer re-armed per release with `TIMER_ABSTIME` (and `TIMER_PRECISE`; `probes/p11_timer.c` compares the variants). A relative or periodic timer would re-phase after a late wake-up; an absolute one-shot does not. Every timer call is checked.
- Priority ceiling for the planner, two layers. Layer 1: the supervisor sets a `procmgr_ability` priority subrange for the non-root uid with `AOP_INHERIT_YES` (so it survives the `exec`), the list ends in a plain `PROCMGR_AID_EOL` (`probes/p12_ability.c` compares the tails), the child starts at the ceiling priority and calls `munlockall()` first. Layer 2: the image boots `procnto-smp-instr -P 11` (`mkqnximage --proc="procnto-smp-instr -P 11"`). The supervisor probes both before every spawn (planner `--ceiling-check`: process, thread and child, FIFO and RR, at 12, 59, 60, 61 and 63; limits read back; no I/O privity, no `setuid(0)`), and the supervisor is written to refuse the run if the first probe fails.
- Resource limits (one table in `target/kc_qnx.h`, every `setrlimit` checked): CORE, NOFILE, DATA, AS, FREEMEM, NPROC, NTHR, TIMERS. `RLIMIT_FSIZE` is not in the table; the planner uid instead has no writable directory (the image's post-start chmods `/data/var/tmp` and the uid's home), and `RLIMIT_FREEMEM` is meant to stop RAM fills through files in `/dev/shmem`, which is world-writable. `tools/qnx/t3.sh` and `tools/qnx/abuse.sh` exercise these limits.
- The planner starts with `fork`, `setsid`, `setuid`, `exec`. `setsid` is used because `SIGCONT` is session-scoped.
- The controller's message channel is created with `_NTO_CHF_PRIVATE` so that other processes are not allowed to `ConnectAttach` to it (the planner isolation test, `tools/qnx/t3.sh`, tries it from the planner's side).
- The door's dispatch channel uses `_NTO_CHF_FIXED_PRIORITY`; `pidin -p envelope_rm ch` shows the channel flags.
- Kernel trace marks use `trace_logf` / `TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, ...)` and are placed only on rare events (fault, fence, respawn, a change of mode), never once per release. `tracelogger` is started in the background with stdin and output redirected.
- The supervisor, controller, door and planner run under the launcher so one process tree owns the run.

## Not done / known limits
- No headless CI for the guest; it is started by hand from WSL2.
- The image is not signed or secured (`mkqnximage` default, no security policy), which is fine for a loopback-only hackathon guest and wrong for anything else.

More tools (manifest trials, abuse tests, door mutants, clock guard and so on) are described in [TOOLS.md](TOOLS.md).
