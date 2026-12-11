# Keeps Control

Video: https://youtu.be/w_GhT7j2XJc

**A simulated robot arm keeps being controlled when the program that plans its moves crashes.** This repo is a QNX 8.0 demonstration of one design that does that.

A planner program proposes where a simulated two-joint arm should go. A separate controller checks every proposal against fixed limits and a keep-out box, and by design it never waits for the planner. In the demo video the planner is killed in the middle of a pick. The controller carries on with its loop, brakes the arm to a stop and holds it. When a fresh planner has been started and delivers a fresh plan, the arm moves again. A second build, the "shared" build, runs the planner inside the controller's own process, for contrast.

## Why it matters

The design goal: when the planning software crashes, the controller keeps running, holds the arm, and the planner is restarted so the work can carry on. What was observed: in the demo video the simulated arm brakes, holds, and moves again after a fresh planner delivers a fresh command. That is one simulated pick. Whether a real production line would keep running needs evidence from a real cell, which this repo does not have.

Why now: learned and AI planners are coming into robots and medical devices. They will crash and misbehave. This demo shows how to let a planner propose moves without trusting it. The planner in the demo follows a script; no AI model runs here.

This is software-in-the-loop testing. The planner, controller, command door (the resource manager), supervisor and restart are the real code, running as real processes on QNX 8.0 (in a QEMU guest). Only the arm and its stop are models. The point is to exercise the software design before touching hardware; one simulated run does not prove it. [What carries over to hardware, and what does not](#what-carries-over-to-hardware-and-what-does-not) is listed below.

This is a QNX 8.0 application demonstration for the QNX Global Hackathon. It is built with the QNX SDP 8.0 `qcc` compiler and runs as a set of QNX processes on a QEMU x86_64 guest.

**Read this with the claims:** the arm is simulated, the "stop" is a simulated stop and not a safety function, nothing here is certified, the planner follows a script (no AI model is called), and no numbers from the QNX runs are published (see [Limits](#limits)).

QNX gives every process its own address space and gives a server the sender's identity from the kernel. This demo uses both to keep an untrusted planner away from the controller.

## Words used in this repo

- **Planner**: the program that proposes arm moves. It is untrusted. Here it replays a fixed script.
- **Controller**: the program (`arm_ctl`) that runs the control loop and moves the simulated arm.
- **Door**: the one path from the planner to the controller. It is a QNX resource manager at `/dev/arm/cmd` (`envelope_rm`). The planner can only `write()` to it.
- **Envelope**: the limits every command is checked against: joint range, speed, acceleration and the keep-out box.
- **Generation**: a number that counts planner lives. Each new planner gets the next generation.
- **Fence**: after a planner dies, its generation is cut off, so any late message from it is ignored.
- **Bounded build**: the isolated build. The planner is a separate process with another user id, a priority ceiling and resource limits. Commands go through the door.
- **Shared build**: the contrast build. The planner is a thread inside the controller's process and there is no door.
- **Host simulation**: the same envelope check and arm model run on an ordinary computer with a simulated clock. It is not QNX and says nothing about QNX behaviour.
- **Mutant**: a test-only build with one check removed on purpose by a compile flag, such as `INGRESS_MUTANT_NO_SENDER_CHECK` (listed in `target/ingress.h`). The tests pass only if they catch it. Mutants get their own names (for example `envelope_rm_mut` in `tools/qnx/build.sh`), and the guest image holds none of them (`BINS` in `tools/qnx/image.sh`).
- **View fixture**: synthetic arm data made only to test the viewer. It is not a simulation result and no checker was run on it.

## QNX 8.0 pieces and where they are

| QNX feature | What it does here | Where |
|---|---|---|
| Resource manager (`resmgr_attach`, `iofunc_*`, dispatch channel with `_NTO_CHF_FIXED_PRIORITY`) | `/dev/arm/cmd` is the only path from the planner to the controller. | `target/envelope_rm.c` |
| Kernel-supplied sender identity (`ConnectClientInfo`, resmgr context info) | The door takes the sender's pid and uid from the kernel, never from the message (by construction; not security-audited). | `target/envelope_rm.c`, `target/door.h` |
| Process creation and death (`fork`, `setsid`, `setuid`, `exec`, `waitpid`) | The supervisor starts the planner as an unprivileged child, notices that it died or went silent, fences it, and starts a fresh one. | `target/supervisor.c` |
| Process abilities (`procmgr_ability`) and resource limits | The planner gets a priority ceiling and is denied process creation. | `target/supervisor.c`, `target/kc_qnx.h` |
| Timer pulse and message receive (`timer_create` with `SIGEV_PULSE_INIT`, `MsgReceivePulse`, `_NTO_CHF_PRIVATE` channel) | The controller's release loop: an absolute one-shot timer sends a pulse, the loop receives it. | `target/arm_ctl.c` |
| Fixed priorities (`SCHED_FIFO`) | Configured as: controller 60, supervisor 50, door 40, telemetry 30, logger 25, planner at most 10. | `target/kc_qnx.h` (`KC_PRIO_*`), `kc_set_fifo()` |
| Process tree and shared memory (`shm_open`, `mmap`) | The launcher starts everything and creates the shared evidence ring. | `target/launcher.c`, `target/kc_qnx.h` |
| Kernel trace marks (`trace_logf`, `TraceEvent`) | Marks on rare events (fault, fence, respawn). | `target/kc_qnx.h` |

Also in `target/`: the door's own classifier (`classify.h`, a second parser that judges the same bytes separately), the seqlock setpoint mailbox between door and controller (`seqlock.h`), the envelope check and keep-out geometry (`envelope.c`, `geometry.c`), and the arm model (`plant.c`). [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) shows who talks to whom.

## Build and run on QNX 8.0

You need your own QNX SDP 8.0 licence and install. Target: QNX 8.0 x86_64 under QEMU with KVM, built with `qcc -Vgcc_ntox86_64`. Versions and options are in [docs/BUILD_QNX.md](docs/BUILD_QNX.md). Run this from a Linux or WSL2 shell, in the repo root:

    # 0. Demo settings. The guest image has its own ssh host key, and the
    #    clock guard refuses to start a run if the host clock drifts (common
    #    under WSL2). Both settings are for these unscored demo runs only;
    #    see docs/TOOLS.md.
    export KC_SSH_OPTS="-o StrictHostKeyChecking=accept-new -o UserKnownHostsFile=$HOME/.kc_known_hosts"
    export KC_CLOCK_GUARD=off

    # 1. Build the nine binaries, make the image, boot the guest under QEMU/KVM.
    tools/qnx/image.sh all

    # 2. Open the live page in a browser on the host. It can be opened now,
    #    before the run starts: it shows "Waiting for the QNX guest stream",
    #    retries about once a second, and connects when step 3 starts the run.
    #    view/index.html?live=http://127.0.0.1:5555/

    # 3. Bounded build: 30 s run, the planner is killed 6 s in.
    tools/qnx/run_trial.sh private/demo demo_bounded \
      "--build bounded --period-ms 10 --duration-s 30 --seed 1 --telemetry-port 5555" \
      "--at-ms 6000 kill-planner"

    # 4. Shared build, same fault, for contrast.
    tools/qnx/run_trial.sh private/demo demo_shared \
      "--build shared --period-ms 10 --duration-s 30 --seed 1 --telemetry-port 5555" \
      "--at-ms 6000 kill-planner"

    # 5. Shut the guest down.
    tools/qnx/image.sh stop

What you should see in the live page (it also reconnects after a run ends, so it can stay open for step 4):

- **Bounded build:** a stream of arm poses as the scripted plan runs. At 6 s the planner is killed. The page lights "Planner killed", a fresh planner starts, and the arm moves again ("Motion resumed"). The stream is a 10 Hz sample of the controller, so the braking and the hold in between can fall between two samples and may not light on the page; step 5 of the exercise below checks the hold in the recorded ring.
- **Shared build:** the same stream and the same kill, but the planner and the controller are one process, so the kill takes the controller down with it, the stream stops and nothing restarts.

`run_trial.sh` also copies the run's evidence ring and logs to `private/demo/` (git-ignored; see Limits). To read a ring with the independent checker: `python -I host/check.py private/demo/demo_bounded.ring`. The options are explained in [docs/BUILD_QNX.md](docs/BUILD_QNX.md). No QNX header, library, binary or image is in this repo.

## Commissioning exercise: planner crash

A short exercise for an integrator who wants to see how a cell behaves when the planner fails. It uses the commands in the run block above (steps 0 to 5) with the live page open. It records what you observe. It has no pass or fail threshold and no numbers.

1. Start the bounded run (step 3). **Observe:** the arm moves through the scripted pick and the page says "Planner running".
2. The planner is killed at the scheduled time (`faultctl kill-planner`). **Observe:** the page lights "Planner killed". The position stream keeps arriving, so the page does not say "Signal lost".
3. **Observe:** the arm moves again and the page says "Motion resumed" and "Fresh planner ready". The supervisor has started a fresh planner (a new generation).
4. **What the live page can miss.** The stream is a 10 Hz sample of the controller. The braking, the hold and the restart can each fall between two samples, so "Braking", "Holding" and "Planner restarting" may not light on the live page.
5. **Check the hold in the recording.** Read the run's ring with the independent checker, `python -I host/check.py private/demo/demo_bounded.ring`, and find the line "first applied recovery after the arm is settled". The arm does not go from braking straight into motion: the controller takes a new command only from hold (`plant_control()` in `target/plant.c`).
6. For contrast, run the shared build (step 4). The kill hits the one process that holds both the planner and the controller. **Observe:** the stream stops, the page says "Signal lost" and "Last reported position", the arm is greyed, and nothing restarts.
7. Shut the guest down (step 5).

In this demo the supervisor restarts the planner by itself and motion resumes by itself. On a real cell, decide who approves a restart before motion resumes.

## See it without a QNX licence

Open `view/index.html` in a browser. It works from a local file with no install and no network. It replays recorded **host simulation** runs: a 3D arm view (2D fallback), a timeline, and a panel with the independent checker's result. By default the page opens in film mode (events only, no numbers on screen); add `?film=0` to see the replay details. With a QNX guest running, the same page can show the live stream: `view/index.html?live=http://127.0.0.1:5555/`.

The page can show two kinds of embedded data, and each is labelled on screen:

- `view/hostsim/` holds a copy of the host-simulation rings and checker output, labelled `HOST SIMULATION: not QNX`.
- `view/fixtures/` holds synthetic trajectories labelled `VIEW FIXTURE: synthetic`. They are not a simulation result and no checker was run on them.

Neither is QNX data. To rebuild and re-check the host simulation yourself, see [REPRODUCE.md](REPRODUCE.md). The host simulation uses the same envelope check, arm model and checker as the QNX build, on an ordinary computer with a simulated clock.

## Beyond the crash (host simulation, not QNX)

This section is **host simulation on an ordinary PC**. It is not QNX and is not evidence of QNX behaviour. It shows two cases the QNX video does not: a late command from the dead planner being refused after the fence, and a planner that hangs (alive but silent) instead of crashing. The simulation (`host/hostsim.c`) runs the same envelope check (`target/envelope.c`), controller rule (`target/plant.c`) and mailbox (`target/seqlock.h`) as the QNX build, with a simulated clock.

Setup is the virtual environment in [REPRODUCE.md](REPRODUCE.md) (step 1). Then, from the repo root (on Linux or macOS use `.venv/bin/python`):

1. Build and run the simulation:

        .venv/Scripts/python -I tools/build.py sim

   This writes `control`, `kill` and `hang` runs to `results/hostsim/`.

2. **A stale command from the old planner generation is refused.** In the kill run, `hostsim.c` fences the dead planner and then, shortly after, sends one more command stamped with the old generation (`ACT_STRAGGLER`). Look at `results/hostsim/kill.stats.json`: `straggler_old_generation_rejected` and `envelope.rejects.STALE_GEN` are both non-zero. Then run the independent checker:

        .venv/Scripts/python -I host/check.py results/hostsim/kill.ring

   Look for the line "old-generation command applied after fencing", which reports none applied, and for `RESULT PASS (HOST SIMULATION)`. The refusal itself is the generation test in `envelope_check()` (`target/envelope.c`).

3. **A hung planner is detected and replaced.** Run the checker on the hang run:

        .venv/Scripts/python -I host/check.py results/hostsim/hang.ring

   Look for `fault hang` in the header line and for "observed fault is the one expected (--expect): hang observed, hang expected". Here the planner process is still alive but sends no heartbeat. The simulated supervisor sees the missed heartbeat, kills the planner, fences its generation and starts a fresh one, and the checker finds the arm braked, held and restarted within its limits. To see it, open `view/index.html?run=hostsim-hang&film=0` (labelled HOST SIMULATION).

4. **Run the same cases in all four motion phases:**

        .venv/Scripts/python -I tests/test_runs.py

   It prints only failures, then a last line like `Runs: ... checks, 0 failed`. The kill and hang checks, including "the in-flight old-generation command is rejected STALE_GEN", are in `tests/test_runs.py`.

The QNX build has the same fault: `faultctl hang` (see `target/faultctl.c`), run through `tools/qnx/run_trial.sh` the same way as `kill-planner`, for example with `"--at-ms 6000 hang"`. This repo publishes no QNX result for it.

## Use this pattern in your system

You can copy the design without copying the demo. The pieces, each with its file and function:

| Piece | What it does | Where |
|---|---|---|
| Command gate | A resource manager at `/dev/arm/cmd` is the only way in. `io_write_h()` reads the sender's pid from the resource manager context and its uid from `ConnectClientInfo()`, and reads at most 64 bytes of the message. `ingress_write()` refuses any sender that is not the registered planner of the current generation. | `target/envelope_rm.c` (`io_write_h`), `target/ingress.c` (`ingress_write`), `target/door.h` (`door_write`) |
| Envelope checks | Every command is checked in a fixed order: request rate, format, sequence number, generation, age, joint range, speed, acceleration and the keep-out box. Plain C with no OS calls. | `target/envelope.c` (`envelope_check`), `target/geometry.c` |
| Controller | Brakes when it has no usable command, holds when the arm is still, and takes a new command only from hold. | `target/plant.c` (`plant_control`) |
| Motion loop | Timer pulse wakes the loop, which reads the mailbox without waiting for the planner and calls the controller. | `target/arm_ctl.c` (`main`), `target/seqlock.h` (`mbox_poll`) |
| Supervisor | Cuts off a dead planner's generation (`fence()`), then starts a replacement as an unprivileged child with a priority ceiling after its checks (`spawn_planner()`). | `target/supervisor.c` |
| Command format | What a planner sends: a 40-byte little-endian write with magic, version, type, sequence number, generation, timestamp, two joint targets (micro-radians), requested speed and acceleration, and a checksum. A separate 8-byte heartbeat write (`KCHB` plus a number) tells the supervisor the planner is alive. | `target/envelope.h` (the wire layout comment, `ENV_CMD_LEN`), `target/kc_qnx.h` (`KC_HB_MAGIC`), `target/door.h` (`door_message`) |

To try the design without a QNX licence, the host simulation runs the same envelope check and arm model on an ordinary computer; see [REPRODUCE.md](REPRODUCE.md). It is not QNX and says nothing about QNX behaviour.

## Limits

- The arm is simulated. There is no hardware.
- The "stop" is simulated. It is not a safe torque off and not a safety function.
- Not certified, and not evidence for any certification.
- The planner follows a scripted plan; no AI model is called.
- Results from the QNX guest (times, counts, pass or fail verdicts, rings, logs, traces) are not published in this repo, because the QNX SDP licence terms do not allow it without BlackBerry's prior written approval. The repo makes no claim about timing or about temporal interference.
- The priorities, the 10 Hz stream, the heartbeat and the other time values in the code are configured values, not measurements.

## What carries over to hardware and what does not

Carries over (software-in-the-loop, on QNX 8.0 in a QEMU guest):

- The shape of the software: the planner, controller, command gate, supervisor and restart as separate processes, and the command format between them.
- The gate's logic: kernel-supplied sender identity, the envelope checks, the generation fence.
- The controller's rule: brake without input, hold, resume only from hold.
- The supervisor's order of work: fence the old planner, check cleanup, start a new one.

Does not carry over:

- Arm physics and drives. The arm is a model.
- The stop. It is a simulated stop. A real cell needs a certified safety function such as safe torque off.
- Timing. QEMU on a laptop is not a real-time board, so this repo makes no timing claims.
- Field faults, for example fieldbus and drive faults.

Next step: run the same binaries against a real arm's drives (hardware-in-the-loop).

## Who it is for

- **QNX developers:** a worked example of a resource manager, kernel-supplied sender identity, fixed priority and supervised restart.
- **Integrators:** rehearse planner faults during commissioning, and decide when an operator must approve a restart.
- **Medical-robot teams:** test whether the controller holds through a planner restart.
- **Planner developers:** the interface your planner must speak.

## Layout

| Path | What |
|---|---|
| `target/` | The QNX 8.0 code |
| `host/` | Host simulation (`hostsim.c`), the independent checker (`check.py`), ring format header |
| `view/` | Operator page: replay and live view (vendored three.js, no network). `view/hostsim/` and `view/fixtures/` are the embedded data described above |
| `tools/` | `build.py` (host build and tests); `tools/qnx/` (build, image, trial and checker scripts for the guest; `tools/qnx/g` runs one command in the guest over ssh) |
| `tests/`, `probes/` | Tests, and small QNX probe programs |
| `docs/` | [BUILD_QNX.md](docs/BUILD_QNX.md), [ARCHITECTURE.md](docs/ARCHITECTURE.md), [RING_FORMAT.md](docs/RING_FORMAT.md), [TOOLS.md](docs/TOOLS.md) (the author's trial tooling, optional) |

Some code comments cite design-history labels (for example "SPEC section 6", "Q5 item 3", "T3", "R2"). They refer to private planning notes that are not in this repo. Each comment still says what the code does; the labels can be ignored.

## How this was made

Walter Guevara started this project on December 8, 2026, for the QNX Global Hackathon and built it with AI coding assistance. The video narration is an AI voice clone of his voice, used with his consent. Everything in this repo was made for the hackathon except the vendored three.js library (see [NOTICE](NOTICE)).

## Licence and third-party notices

MIT, see [LICENSE](LICENSE). Third-party notices (three.js, Playwright) are in [NOTICE](NOTICE). QNX is a trademark of BlackBerry Limited; this project is not affiliated with or endorsed by BlackBerry or QNX.
