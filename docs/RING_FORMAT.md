# Evidence ring dump format (version 2)

Written by `host/hostsim.c` (HOST SIMULATION: not QNX, not timing evidence) and read by `host/check.py`. The QNX guest writes the same layout from its shared-memory ring; the header label and the TARGET flag (below) say which writer produced a dump. This file is the format contract for the operator page (`view/`).

All integers are little-endian, offsets are bytes, there are no struct overlays. A dump is a 320-byte header followed by `n_records` records of 32 bytes.

**Version history.** Version 1 had no identity fields and no provenance, so the checker could not verify who sourced a recovery or which build and fault a ring belonged to, and a 32-byte commit has no free byte. Version 2 (this file) therefore adds, without changing any existing field: the build, observed-fault and flood-exposure fields in the formerly reserved header bytes 304 to 319, and a new record kind 3 (SRC). `version` in the header is 2. Later changes to version 2 were additive and are listed below: the TRIAL event (code 8) and tighter rules for FAULT_OBS (flood onset), SRC records (one per apply ID, no carry across HOLD) and the commit generation. A reader that only draws arms (the 3D view) may ignore kind 3 records and bytes 304 to 319 but must accept `version` 2 and skip unknown kinds rather than fail. The checker still reads version 1 rings (no SRC, no identity) but they can never PASS a scored verdict: the identity line fails.

**Fields and events added after the first version 2 text (version 2 stays additive).** Header byte 306 (`flags`, formerly reserved): bit 7 = TARGET, the ring was written by the QNX target; the checker then requires every piece of evidence the target promises (below). New record kind 4, SAMPLE: `id` = release ID, `gen`, `stamp` = the instant the plant state logged in commit `id` was taken (the controller's clock read at the start of the release; before the commit stamp). With SAMPLE records the checker computes every interval (acceleration, margin, contiguity) from sample times; the commit stamp stays the lateness measure. New events: 9 CEILING (`a` generation, `b` 1 when the supervisor's priority-ceiling, resource-limit and privilege probe passed for that generation, `c` probe status), 10 and 11 MANIFEST0 and MANIFEST1 (the 32 bytes of the trial manifest's sha256 as `a`, `b`, `c` of each, little-endian, first 16 bytes in MANIFEST0), 12 DOOR_STATS (written by logd after the door has stopped: `a` invalid-tagged commands the door accepted, `b` accepted, `c` received; exactly one per bounded target ring), 13 PHASE_OBS (the injector saw the first command of a phase accepted: `stamp` is that command's acceptance stamp, `a` the phase index plus one in the built-in plan, `b` its sequence number). Header flags bit 6 (0x40): the run came from a scored manifest, so the ring must carry MANIFEST0 and MANIFEST1. Bit 5 (0x20): the demo option `--repeat` was used; the checker FAILs such a ring. KILL (7) now carries `b` = 0 when the kill was sent and the process reaped, bit 0 set if the kill failed, bit 1 set if the reap timed out. The header's fault byte and the scored fault are the FIRST FAULT_OBS in time; any later FAULT_OBS stays in the record and the checker names it as unexpected (a FAIL line), it does not replace the scored fault. FAULT_OBS for a hang is stamped at the missed-heartbeat deadline (last accepted heartbeat plus 75 ms), DETECT at the poll that noticed it, FENCE at detection (before the kill); for a kill FAULT_OBS is the clock read immediately after `waitpid` returns.

## Header (320 bytes)

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 8 | magic | ASCII `KCRING01` |
| 8 | 4 | version | 2 (1 for the first-version dumps) |
| 12 | 4 | rec_size | 32 |
| 16 | 8 | cps | clock cycles per second (host sim: 1,000,000,000, so 1 cycle = 1 ns). One clock for every stamp in the file |
| 24 | 8 | t0 | clock value at release 0 |
| 32 | 8 | period | P in cycles (5 ms = 5,000,000) |
| 40 | 4 | n_records | records present |
| 44 | 4 | capacity | ring capacity in records |
| 48 | 4 | dropped | records lost to a full ring; non-zero withholds a clean verdict |
| 52 | 4 | total_releases | N, the number of releases the run was meant to make (IDs 0..N-1) |
| 56 | 8 | clamp_count | controller outputs limited to plus or minus A_max (reported, not scored) |
| 64 | 32 | run_id | NUL-padded ASCII |
| 96 | 96 | label | NUL-padded ASCII; host sim: `HOST SIMULATION: not QNX, not timing evidence` |
| 192 | 4 | goal_theta1 | signed micro-radians, pose that completes the pick |
| 196 | 4 | goal_theta2 | signed micro-radians |
| 200 | 4 | stale_ms | setpoint expiry S in ms (100) |
| 208 | 96 | scene | 12 IEEE doubles: L1, L2, w (link half-width), box x0, y0, x1, y1, theta1 min, theta1 max, theta2 min, theta2 max, A_max |
| 304 | 1 | build | version 2: 0 unspecified, 1 bounded, 2 shared. The writer states which build produced the run |
| 305 | 1 | fault | version 2: the fault type OBSERVED during the run (0 none, 1 kill, 2 hang, 3 flood, 4 freeze); must equal the type in the FAULT_OBS event |
| 306 | 1 | flags | bit 7 TARGET (written by the QNX target; its evidence is then required); other bits zero |
| 307 | 1 | reserved | zero |
| 308 | 4 | flood_min_rx | version 2: requests the handler received in its slowest second of the flood window (0 when there was no flood) |
| 312 | 4 | flood_accepted | version 2: commands accepted during the flood window |
| 316 | 4 | flood_ms | version 2: length of the flood window in ms (20,000 for a full flood) |

## Record (32 bytes), common prefix

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | `id`: release ID for kind 0 and 2; event code for kind 1 |
| 4 | 1 | `kind`: 0 commit, 1 event, 2 missed, 3 SRC (version 2) |
| 5 | 1 | `gen`: generation in force at the controller (kind 0, 2); the command's own generation (kind 3) |
| 6 | 1 | `mode`: 0 RUN, 1 BRAKE, 2 HOLD (kind 0) |
| 7 | 1 | `src_gen`: generation of the setpoint that produced the output; 0 when none (BRAKE, HOLD) |
| 8 | 8 | `stamp`: clock cycles |

### Kind 0, commit (release k)
Stamp is taken right after the actuator command is stored. One per ID; a second is DUPLICATE. Scheduled release time is `t0 + id * period`.

| Offset | Size | Field | Unit |
|---:|---:|---|---|
| 16 | 2 | out1, signed | commanded joint-1 acceleration, units of 1e-3 rad/s^2 |
| 18 | 2 | out2, signed | joint 2 |
| 20 | 4 | theta1, signed | micro-radians, plant state when the output was computed |
| 24 | 4 | theta2, signed | micro-radians |
| 28 | 2 | omega1, signed | units of 1e-4 rad/s |
| 30 | 2 | omega2, signed | units of 1e-4 rad/s |

Angle conventions (the scene geometry in the header): planar arm, fixed base at the origin, x right, y up; theta1 is link 1's angle from the base x-axis; theta2 is the elbow angle relative to link 1, so link 2's absolute angle is theta1 + theta2; angles are unwrapped. The plant steps one period under `out` after the commit, so `theta(k+1)` follows `theta(k)` with acceleration `out(k)`.

### Kind 1, event
`id` is the event code. Offsets 16 (u32 `a`), 20 (u32 `b`), 24 (u64 `c`).

| Code | Name | `a` |
|---:|---|---|
| 1 | FAULT_REQ: faultctl request stamp (t_req, reported, never used) | fault type |
| 2 | FAULT_OBS: fault onset t_f as OBSERVED (kill: supervisor sees the death; hang: first missed heartbeat; flood: the handler receives the FIRST flood request, never the faultctl request stamp; freeze: the writer freezes). The checker takes the observed fault ONLY from these events: a FAULT_REQ without a FAULT_OBS is a request that was never observed and fails the identity line | fault type |
| 3 | DETECT: supervisor decision | 1 death, 2 missed heartbeat |
| 4 | FENCE: generation advanced | new generation |
| 5 | ALERT: supervisor alert record | generation |
| 6 | RESPAWN: planner process started | generation |
| 7 | KILL: supervisor killed a hung planner (T_hb after t_f) | generation |
| 8 | TRIAL: written once at `t0` by the harness: which trial this ring is, so a matrix can check that the bounded and shared builds ran matched trials. `a` = seed, `c` = fingerprint of the waypoint plan and the fault schedule (FNV-1a 64 over the plan text and fault type, phase and offset; opaque: equal fingerprints mean the same plan and schedule) | seed |

Fault types: 1 kill, 2 hang, 3 flood, 4 freeze (writer frozen mid-record).

### Kind 2, missed
Controller logged a skipped release ID (`id`, `stamp` = when noticed). The host sim never writes one; the checker counts it as MISSED, separate from MISSING (no record at all).

### Kind 3, SRC (version 2): where a RUN commit's setpoint came from
Written by the controller immediately BEFORE the first commit that applies a command, and again whenever the applied command changes (a new sequence number or generation) and at the first RUN commit after any BRAKE or HOLD. A RUN segment is a maximal run of RUN commits. The FIRST commit of a segment must have an SRC record whose `apply_id` equals its own ID: a source never carries across BRAKE or HOLD into a new segment. Within a segment the source of RUN commit `n` is the SRC record with the greatest `apply_id` that is at most `n`. There is at most ONE SRC record per `apply_id`; a second is a hard error. Fields: `id` (offset 0) = the command's sequence number within its generation; `gen` (offset 5) = the command's generation; `stamp` (offset 8) = the ACCEPTANCE stamp, when the door stored the command in the mailbox; offset 16 u32 `apply_id` = release ID of the commit it first applies to; offsets 20 to 31 reserved (zero).

This is what lets the checker establish provenance: a RUN commit must have a source whose generation equals BOTH the commit's `src_gen` and the commit's own `gen` (the controller's generation: a commit whose controller generation is older, or in any way different, from its source command's fails provenance), whose acceptance stamp is not after the commit, and whose age at the release (release time minus acceptance stamp) is at most S. After a fence, every RUN commit must be sourced from a command of the new generation accepted after the FENCE record and after the RESPAWN record of that generation. Every number is a stamp on the one clock.

## What the checker derives (never imports the validator)
This section lists the checker's criteria. They are what the checker tests for, not results; no results from the QNX guest are published here.

Lateness (commit stamp minus scheduled release, late when over P/2; every commit record is timed BEFORE de-duplication, so a late duplicate counts as late and as duplicate); missed, missing, duplicate and dropped; a commit AND a MISSED record for one ID is a hard error (conflicting); braking start (first BRAKE commit at or after t_f); settled (all joint speeds under 0.02 rad/s for 5 consecutive commits that are consecutive release IDs with usable measured intervals: a missing or unchecked interval resets the streak); first applied recovery (the first RUN commit sourced from a command of the new generation, accepted after the fence AND the respawn, not expired, after settled) and restart time from t_f to it; old-generation commands after the fence; keep-out clearance with link segments, linear interpolation in sub-steps of at most 0.1 degrees per joint, and the margin m from the measured interval. An interval is UNCHECKED, and fails clearance, when it is over 2P or not positive, when the acceleration implied by the speed samples over the MEASURED stamp interval exceeds A_max (computed exactly from the stamps, with 1.5e-4 rad/s of speed rounding and no percentage tolerance), or when a speed sample exceeds 1 rad/s. The stamps are commit times, not the instants the plant state was sampled, so a documented timing uncertainty U (`TIMING_UNC_S` in `host/check.py`) is the one place a bound on that difference would go; it is 0 because the exact test flags none of the intervals of the recorded host runs (`tests/repro_r2_jitter.py`, a regression test for that check); if it is ever non-zero (a proposed value, to be fixed by the author) it enters both the margin m (computed for dt + U) and the acceleration test.

Verdicts. A scored verdict needs the build and the observed fault in the header (version 2) and they must agree with the FAULT_OBS events and with `--expect`. Bounded build: kill and hang get every line; a shared build gets no fence, restart, pick-after-fault or alert lines (a shared hang is judged on braking, clearance, A_max and exposure lines only). For a shared build's hang and flood the late and missed lines (and the clearance intervals left uncheckable by a missing release) are FINDINGS, published as observed, not a FAIL; a conflicting record, lost ring records, a violated A_max or clearance, an exposure not met or an accepted count over the bucket bound still fail. A flood needs an observed onset (a FAULT_OBS event at or after the request, never the request stamp), an exposure window (onset plus `flood_ms`) inside the header's trial and the recorded commits, and the header exposure: at least 1,500 requests in the slowest second over at least 20 s, accepted at most 50 per second times the duration plus 10.

`--scored` is a verdict only on the full scored trial matrix: BOTH builds; control 10, kill 20, hang 10, flood 10 per build (voided trials do not count); every trial 60 s (within 0.5 s); every ring version 2 with a TRIAL event; the same (seed, plan) pairs in the bounded and the shared build, none repeated within a build; no duplicate ring; no synthetic ring (a label containing `SYNTHETIC`); `--expect auto`. Anything less prints `UNSCORED` with the reasons and exits non-zero. An eligible matrix passes when every counted bounded trial passes and the bounded kill restart median (at most 1.0 s) and max (at most 2.0 s) hold; the shared build's failures and findings are published as observed. Without `--scored` the aggregate is printed as UNSCORED, exploratory.

Banner. The run ID and label are printed in the checker's banner, so a header field containing the exact phrase `0 missed` (any case, any spacing), a control byte or a non-ASCII byte is rejected (exit 2). The exact line `0 missed` is printed only as its own verdict line when k = 0 and nothing was dropped.

## Notes for the 3D view
- Draw from `theta1`, `theta2` of kind 0 records only; never interpolate past the last sample; skip kinds you do not know (kind 3 is new in version 2). Time axis: `(stamp - t0) / cps` seconds.
- Mode transitions and event stamps give the braking pulse, the hold banner and the generation change. The checker JSON's `fault_analysis.restart_ms` (not `src_gen` alone) marks the first applied recovery: it needs the SRC provenance described above.
- The checker also writes a JSON result (`results/hostsim/<run>.check.json`) with every number the page may show; the "0 missed" text appears only when `zero_missed_claim` is true.

**More events (version 2 stays additive).** New events: 14 CLEANUP (`a` generation, `b` the number of processes of the planner's uid still alive after the supervisor's /proc scan, 0xFFFFFFFF if the scan could not run; a respawn is legal only after a CLEANUP with `b` = 0), 15 INVALID_APPLIED (the door's own classifier called an applied command invalid: `a` class code, `b` sequence number; any such event fails the trial), 16 DOOR_CLASS (written by logd with DOOR_STATS: `a` requests classified, `b` classified valid, `c` packed counts of the invalid classes; the checker needs `a` to cover every request the door received and the classifier-applied-invalid total to be 0, in both builds). PHASE_OBS now carries `c` = the target of the waypoint the observed command belongs to (two signed 32-bit micro-radian joints packed little-endian, joint 1 low); the checker compares it with the named waypoint of the built-in plan and requires the command's stamp to lie in that waypoint's slice of the plan (the plan starts 0.5 s after t0). FENCE `b` = 1 means a commit was still in flight when the fence wait ended; the checker fails the trial. KILL `b` bit 4 = the cleanup was not verified. The first FAULT_OBS in RECORD order is the scored fault (a later record with an earlier stamp is named, not scored). logd takes its snapshot only after every ring writer has acknowledged the close, and the `.done` marker is created by rename after checked I/O.

**Further events (still version 2, additive).** New event 17 FAULT_DISPATCH, written by the supervisor when a fault was actually delivered (the signal call returned success; for a flood, when the exposure was authorised): stamp = that instant, `a` fault type, `b` generation, `c` the request's sequence number. The scored injection offset is judged on this stamp, not on FAULT_REQ; a target ring needs exactly one, of the manifest's fault. The ring's writers each count their own in-flight appends (`ring_wpid`/`ring_wfl` in the control block): logd copies a ring in which the only in-flight writers are verified dead, counts their torn slots as dropped and writes the number of such writers into the stats file; a live in-flight writer aborts the copy.
