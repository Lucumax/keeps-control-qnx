# Architecture

One page. The code is in `target/`. Terms such as door, fence, generation and envelope are explained in the glossary in the [README](../README.md#words-used-in-this-repo). It is written for QNX 8.0; the portable parts (envelope check, geometry, plant model, seqlock, classifier) are plain C11 and also build on the host.

## Processes

`launcher` (root) creates the shared memory, starts the other processes, and leaves. Priorities are QNX FIFO priorities (higher number runs first); the values are configured in `target/kc_qnx.h`, not measured.

| Process | Source | Priority (configured) | Job |
|---|---|---|---|
| controller `arm_ctl` | `target/arm_ctl.c` | 60 | Periodic release loop. A one-shot `CLOCK_MONOTONIC` timer, re-armed to an absolute time, sends a pulse; the loop waits in `MsgReceivePulse`. Each release: step the arm model, read the setpoint mailbox, choose RUN, BRAKE or HOLD, commit the output, write evidence records. By design it never waits for the planner. |
| supervisor | `target/supervisor.c` | 50 | Starts the planner as a child under an unprivileged uid with a priority ceiling and resource limits, detects its death (`waitpid` polling) or silence (missed heartbeat), fences the dead generation, raises a simulated ALERT, and starts a fresh planner. |
| door `envelope_rm` | `target/envelope_rm.c`, `door.h`, `classify.h`, `ingress.c` | 40 | Resource manager at `/dev/arm/cmd`, the only way for a planner command to reach the controller. |
| telemetry | `target/telemetry.c` | 30 | Optional 10 Hz JSON stream over TCP for the live view. |
| logd | `target/logd.c` | 25 | Copies the evidence ring out of shared memory after the run. |
| planner | `target/planner.c` | 10 (ceiling) | Replays a scripted plan, one waypoint command at a time. Untrusted. |

## Who talks to whom

```
  launcher (root) --fork/exec--> logd, supervisor, door, arm_ctl

                      write() to /dev/arm/cmd
  planner  ------------------------------------>  door (envelope_rm)
  (child of supervisor,                           prio 40: sender check,
   other uid, prio <= 10)                         classifier, envelope
        ^                                                |
        | fork, setsid, setuid, exec;                    | seqlock mailbox
        | waitpid + heartbeat watch                      | (setpoint)
        |                                                v
  supervisor  <---- heartbeat stamp from door     arm_ctl (controller)
  prio 50      ---- fence, restart, ALERT ---->   prio 60, timer pulse
                                                   -> MsgReceivePulse

  every process appends to ONE shared evidence ring; logd copies it out;
  host/check.py reads the copy.
```

- **Planner to controller:** by design only through `write()` to `/dev/arm/cmd`. The door copies at most 64 bytes of a write (`ENV_MSG_MAX`, `target/envelope.h`; a write that declares more than 64 bytes is rejected as a format error), and the only command length it accepts is exactly 40 bytes (`ENV_CMD_LEN`). It takes the sender's pid and uid from the kernel (`resmgr` context info and `ConnectClientInfo`), never from the message, and checks sender, generation, sequence number, staleness, format, rate and the keep-out box. A second classifier (`classify.h`, written separately) judges the same bytes; if a command is applied that the classifier called invalid, that is recorded as a violation.
- **Door to controller:** an accepted command is published into a single-writer, single-reader seqlock mailbox (`target/seqlock.h`). The controller reads it at its next release. A setpoint older than a fixed age expires and the controller brakes to HOLD.
- **Controller's own channel** is created `_NTO_CHF_PRIVATE`, so other processes are not allowed to attach to it.
- **Supervisor to planner:** `fork`, `setsid`, `setuid`, then `exec` of the planner. `procmgr_ability` limits the planner to priorities up to its ceiling and denies it creating processes; resource limits come from one table in `kc_qnx.h`.
- **Evidence:** every process appends records to one shared ring (`docs/RING_FORMAT.md`). `host/check.py` reads the dumped ring with separate code (Python) written without reusing the target's C.

## Bounded and shared builds

| | Bounded (`arm_ctl`) | Shared (`arm_shared`, `-DKC_SHARED`) |
|---|---|---|
| Planner | separate process, other uid, priority ceiling, resource limits | a thread inside the controller's process |
| Admission | through the door (`envelope_rm`), kernel-supplied sender identity | a function call plus the mailbox, no sender check |
| Planner dies | supervisor sees the death, fences, restarts a fresh planner | the process dies with it; nothing is left to restart |
| Same in both | controller loop, plant model, `envelope_check()`, priorities, plan | |

The shared build exists for contrast: the controller code is the same, only the isolation differs.

## Host side

`host/hostsim.c` runs the same envelope check and plant model on an ordinary computer with a simulated clock and writes a ring in the same format. It is labelled HOST SIMULATION wherever it appears and is not QNX. The operator page also embeds synthetic trajectories labelled VIEW FIXTURE (`view/fixtures/`); those come from `tools/make_view_fixture.py`, not from `hostsim.c`, and no checker was run on them.
