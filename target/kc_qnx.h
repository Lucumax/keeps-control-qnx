/* kc_qnx.h: what the QNX processes share (SPEC sections 6, 6.1, 6.2).
 * QNX only.  Shared-memory layout, the evidence ring written by several
 * processes, small helpers.  The portable core (envelope, plant, seqlock)
 * is included unchanged.
 *
 * Shared objects (POSIX shm, /dev/shmem), created by the launcher with mode 0600 and the
 * trusted uid; the planner's uid cannot open any of them (T3):
 *   /kc_ctl   kc_ctl_t   run parameters, generation, planner registration, heartbeat,
 *                        arm state for the door, door counters
 *   /kc_mbox  mbox_t     setpoint mailbox: one writer (the door), one reader (arm_ctl)
 *   /kc_ring  evidence   320-byte header (same layout as docs/RING_FORMAT.md) followed by
 *                        32-byte records; logd copies it to a file after the run
 */
#ifndef KC_QNX_H
#define KC_QNX_H

#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syspage.h>
#include <sys/trace.h>

#include "envelope.h"
#include "geometry.h"
#include "plant.h"
#include "seqlock.h"
#include "ring.h"
#include "kc_manifest.h"
#include "classify.h"

/* Q7 item 7: processes that may append to the ring, each with its own in-flight count */
#define KC_RING_WRITERS 16

#define KC_SHM_CTL  "/kc_ctl"
#define KC_SHM_MBOX "/kc_mbox"
#define KC_SHM_RING "/kc_ring"
#define KC_DEV_CMD  "/dev/arm/cmd"

/* priorities (SPEC section 6) */
#define KC_PRIO_ARM 60
#define KC_PRIO_SUP 50
#define KC_PRIO_RM  40
#define KC_PRIO_LOGD 25
#define KC_PRIO_TELEMETRY 30
#define KC_PRIO_PLANNER 10       /* the ceiling the launcher gives the planner */

/* The planner's resource limits (Q4 item 2).  One table: the supervisor applies it with checked setrlimit()
 * calls, the planner's own probe reads every entry back and fails on a difference (T3 compares the same
 * values in generation 1 and generation 2).  Processes, threads and address space are capped so a fork or thread
 * bomb or a memory hog stays inside what the controller can bear.  RLIMIT_FSIZE is not in the table: file growth is stopped by
 * permissions instead (the planner's uid has no writable directory). */
typedef struct { int res; const char *name; uint64_t v; } kc_limit;
static const kc_limit kc_planner_limits[] __attribute__((unused)) = {
    { RLIMIT_CORE, "CORE", 0 },
    { RLIMIT_NOFILE, "NOFILE", 32 },
    { RLIMIT_DATA, "DATA", 64u << 20 },
    { RLIMIT_AS, "AS", 256u << 20 },
    { RLIMIT_FREEMEM, "FREEMEM", 600 },     /* tenths of a percent of RAM: the planner is refused memory once system-wide use is above 60 percent,
                                             * which is meant to stop it filling RAM through files in /dev/shmem */
    { RLIMIT_NPROC, "NPROC", 6 },
    { RLIMIT_NTHR, "NTHR", 16 },
    { RLIMIT_TIMERS_NP, "TIMERS", 4 },      /* Q5 item 4: timers the planner may hold.  Every timer expiry is delivered by the kernel's tick
                                             * handler, so a process that may create thousands competes with the controller's release timer.
                                             * RLIMIT_SIGEVENT_NP is not used for this (probes/p13_nofork.c reads which timer-related limits can be set). */
};
#define KC_NLIMITS ((int)(sizeof kc_planner_limits / sizeof kc_planner_limits[0]))

/* timing proposals (SPEC sections 6.2 and 7) */
#define KC_HB_PERIOD_MS 50       /* planner heartbeat every 50 ms */
#define KC_HB_MISS_MS 75         /* missed after 75 ms */
#define KC_T_HB_MS 250           /* kill a hung planner this long after the first missed heartbeat */
#define KC_CMD_PERIOD_MS 25      /* planner sends a waypoint every 25 ms */
#define KC_STALE_MS 100          /* S: a setpoint older than this expires into hold */
#define KC_HB_MAGIC "KCHB"       /* heartbeat write: 8 bytes, magic then a sequence number */

#define KC_BUILD_BOUNDED 1
#define KC_BUILD_SHARED 2

/* ---------------------------------------------------------------- shared control block */
typedef struct {
    /* run parameters: written once by the launcher, read-only afterwards */
    uint64_t cps;
    uint64_t period;                    /* P in cycles */
    uint64_t period_ns;                 /* P in nanoseconds */
    uint32_t total_releases;
    uint32_t build;                     /* KC_BUILD_* */
    uint32_t planner_uid, planner_gid;
    uint32_t seed;
    uint64_t trial_fp;                  /* plan + fault schedule fingerprint (TRIAL event) */
    int64_t hook_omit;                  /* T2 detector hooks: release ID to omit, or -1 */
    int64_t hook_delay;                 /* release ID to delay by hook_delay_frac * P, or -1 */
    uint32_t hook_delay_frac_x1000;
    uint32_t t3_self_test;              /* planner runs the T3 isolation attempts at start */
    uint8_t manifest_sha[32];           /* sha256 of the trial manifest, 0 when the run has none; faultctl refuses a different file */
    uint32_t scored;                    /* the manifest says scored: test hooks were refused */
    uint32_t abuse;                     /* Q4 test only: 1 fork bomb, 2 thread bomb, 3 memory hog (planner misbehaves); 0 none */
    uint32_t repeat;                    /* Q4 item D, demo only: the planner repeats its plan; refused with a manifest */
    uint32_t launcher_pid;
    char bindir[96];
    char plan_file[96];                 /* empty: the built-in plan; else the launcher's SNAPSHOT of the plan (Q8 item 3, target/kc_snap.h) */
    uint8_t plan_sha[32];               /* sha256 of the snapshot's bytes: whoever loads it checks them */
    char plan_json[4096];               /* the full plan the launcher LOADED, serialised once (kc_plan_json): what the telemetry header shows (Q6 item 9) */
    char rundir[96];
    char run_id[32];

    /* written by arm_ctl */
    _Atomic uint64_t t0;                /* clock value at release 0; 0 until the run starts */
    _Atomic uint32_t controller_pid;
    _Atomic uint32_t mode;              /* plant_mode of the latest commit */
    _Atomic uint32_t hold_epoch;        /* counts entries into HOLD; the pose is written before it */
    _Atomic int32_t hold_urad[2];
    _Atomic uint32_t done;              /* 1 when the last release is committed */
    _Atomic uint64_t last_stamp;        /* latest commit stamp (telemetry) */
    _Atomic uint32_t last_id;
    _Atomic int32_t th_urad[2];         /* latest plant state (telemetry) */
    _Atomic int32_t om_1e4[2];

    /* written by supervisor */
    _Atomic uint32_t cur_gen;
    _Atomic uint32_t planner_pid;       /* registered sender; 0 = nobody */
    _Atomic uint32_t planner_gen;
    _Atomic uint32_t supervisor_pid;
    _Atomic uint32_t shutdown;
    _Atomic uint32_t hold_banner;       /* 1 while the supervisor has raised the planner-lost alert */
    _Atomic uint32_t respawns;
    _Atomic uint32_t controller_dead;   /* the supervisor saw the controller process die before it finished */
    _Atomic uint32_t logd_pid;
    _Atomic uint32_t tele_pid;
    _Atomic uint32_t sup_ready;         /* 1: the supervisor's ceiling probe passed; 2: it failed (the run is refused) */
    _Atomic uint32_t commit_seq;        /* arm_ctl: odd while a release is being processed (the fence waits for it) */
    _Atomic uint32_t fault_req_seq, fault_req_type, fault_req_gen;   /* faultctl -> supervisor */
    _Atomic uint32_t fault_ack_seq, fault_ack_res;                   /* 0 done, 1 stale generation, 2 no target, 3 signal failed */
    _Atomic int32_t act_out_mrad[2];    /* the actuator register: the plant input, stored before the commit is stamped */
    _Atomic uint32_t act_seq;           /* release ID + 1 of the output in act_out_mrad */

    /* written by the door (envelope_rm or the shared build's door) */
    _Atomic uint64_t hb_stamp;          /* clock value of the last accepted heartbeat */
    _Atomic uint32_t hb_gen;
    _Atomic uint32_t rm_pid;
    _Atomic uint32_t rm_ready;
    _Atomic uint64_t st_received, st_accepted, st_hb;
    _Atomic uint64_t st_rejects[ENV_REASON_COUNT];
    _Atomic uint64_t st_slowest_reject[ENV_REASON_COUNT];   /* cycles */
    _Atomic uint64_t st_invalid_accepted;   /* accepted writes whose seq carries the flood's invalid-class tag */
    _Atomic uint32_t st_last_sender_pid, st_last_sender_uid;
    /* Q5 item 3: the door classifies EVERY request on its own (door.h kc_classify), apart from the envelope's verdict, and links the
     * class to what was applied */
    _Atomic uint64_t st_class[KC_CL_COUNT];  /* requests by class (0 = not provably invalid) */
    _Atomic uint64_t st_invalid_applied;     /* applied although the classifier called the request invalid */
    _Atomic uint32_t flood_auth_gen;         /* the supervisor authorised a flood for this generation (0 = none): exposure starts no earlier */
    _Atomic uint64_t flood_auth_stamp;       /* ... and no earlier than this stamp */
    _Atomic uint64_t plan_start_cyc;         /* the clock value at which the current generation's plan begins (the injector's waypoint binding) */
    _Atomic uint32_t plan_start_gen;
    _Atomic uint64_t cmd_ts;                 /* the applied command's own timestamp (plan time = cmd_ts - plan_start_cyc) */
    /* Q5 item 9: the ring is closed to writers by logd before the snapshot; every writer announces itself first */
    _Atomic uint32_t ring_closed;
    _Atomic uint32_t ring_wpid[KC_RING_WRITERS];      /* Q7 item 7: one slot per writing PROCESS (its threads share it): who ... */
    _Atomic int32_t ring_wfl[KC_RING_WRITERS];        /* ... and how many appends of it are in flight */
    _Atomic uint32_t ring_late_refused;

    /* written by the door: the phase the planner is in, as the door sees it (the last accepted command) */
    _Atomic uint32_t cmd_gate;          /* odd while the next four fields are being written */
    _Atomic int32_t cmd_th_urad[2];
    _Atomic uint64_t cmd_stamp;         /* acceptance stamp of the last accepted command */
    _Atomic uint32_t cmd_seq, cmd_gen;

    /* written by faultctl */
    _Atomic uint64_t flood_req_stamp;       /* nonzero once a flood was requested */
    _Atomic uint32_t shared_hang_flag;
} kc_ctl_t;

/* ---------------------------------------------------------------- the evidence ring */
#define H_MAGIC 0
#define H_CPS 16
#define H_T0 24
#define H_PERIOD 32
#define H_NREC 40
#define H_CAP 44
#define H_DROPPED 48
#define H_TOTAL 52
#define H_CLAMP 56
#define H_RUNID 64
#define H_LABEL 96
#define H_GOAL 192
#define H_STALE 200
#define H_SCENE 208
#define H_BUILD 304
#define H_FAULT 305
#define H_FLAGS 306                      /* Q4: evidence flags, see KC_FLAG_* */
#define H_FLOOD_MIN 308
#define H_FLOOD_ACC 312
#define H_FLOOD_MS 316

/* H_FLAGS bits.  TARGET says the ring was written by the QNX target; the checker then requires every other
 * piece of evidence the target promises (SAMPLE per commit, manifest hash, ceiling probe per generation). */
#define KC_FLAG_TARGET 0x80u

typedef struct {
    uint8_t *base;                      /* header */
    uint8_t *recs;
    _Atomic uint32_t *n;                /* records reserved (may exceed cap) */
    _Atomic uint32_t *dropped;
    _Atomic uint64_t *clamp;
    uint32_t cap;
    /* Q5 item 9: the writer gate.  NULL until kc_ring_gate() (logd, host tools): then no gating.  `inflight` is THIS process's slot (Q7 item 7). */
    _Atomic uint32_t *closed;
    _Atomic int32_t *inflight;
    _Atomic uint32_t *late_refused;
} kc_ring_t;

static inline uint64_t kc_now(void) { return ClockCycles(); }
static inline uint64_t kc_syscps(void) { return SYSPAGE_ENTRY(qtime)->cycles_per_sec; }

/* Map a shared object.  create != 0: the launcher makes it (0600, zero length -> size). */
static inline void *kc_shm_map(const char *name, size_t size, int create, int writable)
{
    int fd, flags = create ? (O_RDWR | O_CREAT | O_TRUNC) : (writable ? O_RDWR : O_RDONLY);
    void *p;
    fd = shm_open(name, flags, 0600);
    if (fd == -1) return NULL;
    if (create && ftruncate(fd, (off_t)size) != 0) { close(fd); return NULL; }
    p = mmap(NULL, size, writable || create ? (PROT_READ | PROT_WRITE) : PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}

/* The number of releases and the ring's capacity for a run (Q7 item 9).  Checked as DOUBLES and as 64-bit integers BEFORE anything is
 * converted to the 32-bit fields, so a huge or odd duration or period is refused instead of wrapping.  The capacity is 2 N + 8192 plus 128 per
 * second: command records grow with time, not only with the number of releases.  Returns 0, or -1 when the run is refused. */
#define KC_MAX_RELEASES 4000000.0
#define KC_MAX_RING_RECORDS (1u << 24)
static inline int kc_ring_capacity(double duration_s, uint64_t period_ns, uint32_t *n_out, uint32_t *cap_out)
{
    double nd;
    uint64_t cap64;
    if (!(duration_s >= 0.1 && duration_s <= 3600.0) || period_ns == 0) return -1;
    nd = duration_s * 1e9 / (double)period_ns + 0.5;
    if (!(nd >= 1.0 && nd <= KC_MAX_RELEASES)) return -1;
    cap64 = 2ull * (uint64_t)nd + 8192ull + 128ull * (uint64_t)(duration_s + 1.0);
    if (cap64 > KC_MAX_RING_RECORDS) return -1;
    *n_out = (uint32_t)nd;
    *cap_out = (uint32_t)cap64;
    return 0;
}

static inline size_t kc_ring_bytes(uint32_t cap) { return RING_HDR_SIZE + (size_t)cap * RING_REC_SIZE; }

static inline void kc_ring_attach(kc_ring_t *r, void *base)
{
    r->base = (uint8_t *)base;
    r->recs = r->base + RING_HDR_SIZE;
    r->n = (_Atomic uint32_t *)(r->base + H_NREC);
    r->dropped = (_Atomic uint32_t *)(r->base + H_DROPPED);
    r->clamp = (_Atomic uint64_t *)(r->base + H_CLAMP);
    r->cap = *(uint32_t *)(r->base + H_CAP);
    r->closed = NULL; r->inflight = NULL; r->late_refused = NULL;
}

/* A process that writes the ring while the run is on joins the gate: it claims a slot (by its pid) and every append is announced in
 * the slot's count before the process looks at `ring_closed`, so once logd has closed the ring and seen every count reach zero, no
 * writer is in the middle of a record and none will start one (a late writer is refused and counted).  Q5 item 9.  Q7 item 7: the
 * counts are PER WRITER, so a writer killed inside an append is identified by its pid and, if verified dead, its torn record is
 * counted as dropped instead of costing the run its ring.  Returns 0, or -1 when every slot is taken by another pid (the caller must
 * not write the ring then). */
static inline int kc_ring_gate(kc_ring_t *r, kc_ctl_t *ctl)
{
    uint32_t me = (uint32_t)getpid(), k;
    r->closed = &ctl->ring_closed; r->late_refused = &ctl->ring_late_refused; r->inflight = NULL;
    for (k = 0; k < KC_RING_WRITERS; k++) {
        uint32_t cur = atomic_load(&ctl->ring_wpid[k]);
        if (cur == 0 && atomic_compare_exchange_strong(&ctl->ring_wpid[k], &cur, me)) cur = me;
        if (cur == me) { r->inflight = &ctl->ring_wfl[k]; return 0; }      /* (a failed exchange leaves `cur` as the winner, possibly another thread of this process) */
    }
    return -1;
}

/* logd after the ring is closed and the in-flight counts have had their time to drain (Q7 item 7): returns how many writers with an
 * append still in flight are ALIVE (each of them aborts the copy), and sets *salvaged to how many such writers are verified dead (their
 * reserved record is torn, counted as dropped by the copy).  `alive` is the caller's test of a pid. */
typedef int (*kc_alive_fn)(uint32_t pid, void *ctx);
static inline int kc_ring_gate_check(kc_ctl_t *ctl, kc_alive_fn alive, void *ctx, uint32_t *salvaged)
{
    int live = 0, k;
    *salvaged = 0;
    for (k = 0; k < KC_RING_WRITERS; k++) {
        uint32_t pid = atomic_load(&ctl->ring_wpid[k]);
        if (pid == 0 || atomic_load_explicit(&ctl->ring_wfl[k], memory_order_seq_cst) == 0) continue;
        if (alive(pid, ctx)) live++; else (*salvaged)++;
    }
    return live;
}

/* Append one 32-byte record built on the caller's stack.  Many writers, no lock:
 * the slot is reserved with an atomic add; the kind byte is stored last, so a
 * reader that finds the 0xFF fill in the kind byte knows the slot is not complete. */
static inline void kc_ring_put(kc_ring_t *r, const uint8_t rec[RING_REC_SIZE])
{
    uint32_t i;
    uint8_t *p;
    if (r->inflight) {
        atomic_fetch_add_explicit(r->inflight, 1, memory_order_seq_cst);
        if (atomic_load_explicit(r->closed, memory_order_seq_cst)) {
            atomic_fetch_sub_explicit(r->inflight, 1, memory_order_seq_cst);
            atomic_fetch_add_explicit(r->late_refused, 1u, memory_order_relaxed);
            return;
        }
    }
    i = atomic_fetch_add_explicit(r->n, 1u, memory_order_relaxed);
    if (i >= r->cap) {
        atomic_fetch_add_explicit(r->dropped, 1u, memory_order_relaxed);
    } else {
        p = r->recs + (size_t)i * RING_REC_SIZE;
        memcpy(p, rec, 4);
        memcpy(p + 5, rec + 5, RING_REC_SIZE - 5);
        atomic_thread_fence(memory_order_release);
        ((volatile uint8_t *)p)[4] = rec[4];
    }
    if (r->inflight) atomic_fetch_sub_explicit(r->inflight, 1, memory_order_release);
}

static inline void kc_ev(kc_ring_t *r, uint32_t code, uint64_t stamp, uint32_t a, uint32_t b, uint64_t c)
{
    uint8_t rec[RING_REC_SIZE];
    ring_t t;
    memset(rec, 0, sizeof rec);
    t.buf = rec; t.n = 0; t.cap = 1; t.dropped = 0;
    ring_event(&t, code, stamp, a, b, c);
    kc_ring_put(r, rec);
}

static inline void kc_src(kc_ring_t *r, uint32_t seq, uint8_t gen, uint64_t accept, uint32_t apply_id)
{
    uint8_t rec[RING_REC_SIZE];
    ring_t t;
    memset(rec, 0, sizeof rec);
    t.buf = rec; t.n = 0; t.cap = 1; t.dropped = 0;
    ring_src(&t, seq, gen, accept, apply_id);
    kc_ring_put(r, rec);
}

static inline void kc_missed(kc_ring_t *r, uint32_t id, uint64_t stamp, uint8_t gen)
{
    uint8_t rec[RING_REC_SIZE];
    ring_t t;
    memset(rec, 0, sizeof rec);
    t.buf = rec; t.n = 0; t.cap = 1; t.dropped = 0;
    ring_missed(&t, id, stamp, gen);
    kc_ring_put(r, rec);
}

static inline void kc_sample(kc_ring_t *r, uint32_t id, uint64_t stamp, uint8_t gen)
{
    uint8_t rec[RING_REC_SIZE];
    ring_t t;
    memset(rec, 0, sizeof rec);
    t.buf = rec; t.n = 0; t.cap = 1; t.dropped = 0;
    ring_sample(&t, id, stamp, gen);
    kc_ring_put(r, rec);
}

static inline void kc_commit(kc_ring_t *r, uint32_t id, uint64_t stamp, const double out[2],
                             const double th[2], const double om[2], uint8_t gen, uint8_t mode, uint8_t src_gen)
{
    uint8_t rec[RING_REC_SIZE];
    ring_t t;
    memset(rec, 0, sizeof rec);
    t.buf = rec; t.n = 0; t.cap = 1; t.dropped = 0;
    ring_commit(&t, id, stamp, out, th, om, gen, mode, src_gen);
    kc_ring_put(r, rec);
}

/* Trace marks (SPEC 11, probe 6): a user event in the kernel trace, so a traced run shows the scheduler
 * events around a fault next to our own instants.  Costs one kernel call; used only for rare events (a
 * fault, a fence, a respawn, a change of the arm's mode), never once per release. */
static inline void kc_mark(const char *what, unsigned a)
{
    trace_logf(_NTO_TRACE_USERFIRST + 1, "KC %s %u", what, a);
}

/* The same without any formatting: a fixed string, safe in the release loop. */
static inline void kc_mark_lit(unsigned id, const char *literal)
{
    TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, _NTO_TRACE_USERFIRST + id, literal);
}

static inline const char *kc_ev_name(uint32_t code)
{
    static const char *const n[] = { "?", "FAULT_REQ", "FAULT_OBS", "DETECT", "FENCE", "ALERT", "RESPAWN", "KILL", "TRIAL", "CEILING",
                                     "MANIFEST0", "MANIFEST1", "DOOR_STATS", "PHASE_OBS", "CLEANUP", "INVALID_APPLIED", "DOOR_CLASS", "FAULT_DISPATCH" };
    return code < sizeof n / sizeof n[0] ? n[code] : "?";
}

/* A ring event that also leaves a trace mark. */
static inline void kc_evm(kc_ring_t *r, uint32_t code, uint64_t stamp, uint32_t a, uint32_t b, uint64_t c)
{
    kc_ev(r, code, stamp, a, b, c);
    kc_mark(kc_ev_name(code), a);
}

/* Stamp after a store: the store is ordered before the clock read (compiler and CPU).  The release loop stores the
 * plant input and then stamps the commit; without the fences an ordinary assignment could be kept in a register or
 * retire after the stamp (Q4 item 5). */
static inline uint64_t kc_stamp_after_store(void)
{
    atomic_thread_fence(memory_order_seq_cst);
#if defined(__x86_64__)
    __asm__ __volatile__("mfence\n\tlfence" ::: "memory");
#endif
    return ClockCycles();
}

/* Set the thread's scheduling to SCHED_FIFO at `prio`.  Returns 0 or an errno. */
static inline int kc_set_fifo(int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

static inline void kc_sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000; ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* The home pose and the goal pose of the built-in plan (docs/RING_FORMAT.md goal fields). */
#define KC_HOME_TH1 1.0009
#define KC_HOME_TH2 (-1.9106)

#endif
