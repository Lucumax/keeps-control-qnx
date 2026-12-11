/* arm_ctl: the controller of Keeps Control (SPEC sections 6 and 6.2).  QNX 8.0 only.
 * Built twice from this file: `arm_ctl` (bounded build; the planner is another process behind the
 * resource manager) and, with -DKC_SHARED, `arm_shared` (shared baseline, SPEC 6.3: the same
 * controller, plant, envelope_check(), priorities and plan, but the planner is a thread of this
 * process and admission is a function call plus the mailbox, so there is no sender check).
 *
 * The release loop:
 *   - one-shot timer re-armed for an absolute CLOCK_MONOTONIC time per release (a delayed pulse
 *     delays one release only, it does not shift the schedule), pulse received with MsgReceivePulse.  Every timer call is
 *     checked.  TIMER_PRECISE is passed (probes/p11_timer.c compares the variants; its output stays private);
 *   - on each pulse: read ClockCycles() (the SAMPLE time), compute the current release ID from t0 and P, log every
 *     skipped ID as MISSED, step the plant by the measured sample-to-sample time under the output held in the actuator
 *     register (shared control block), read the setpoint mailbox, decide RUN / BRAKE / HOLD, store the new output into the
 *     actuator register (the commit), order that store before the clock read, stamp, and write the SAMPLE and commit
 *     records into the shared evidence ring.  commit_seq is odd while a release is being processed: the supervisor's
 *     fence waits for it, so no old-generation command is applied after the FENCE stamp;
 *   - nothing in the loop blocks on a lower-priority thread, allocates, prints or touches a file.
 * The plant is the portable plant.c; its state is advanced by the measured interval so the speeds
 * logged at two commits agree with the logged stamps (host/check.py recomputes this). */
#include "kc_qnx.h"
#ifdef KC_SHARED
#include "door.h"
#include "planner_core.h"
#include "kc_snap.h"
#endif

static kc_ctl_t *ctl;
static mbox_t *mbox;
static kc_ring_t ring;

#ifdef KC_SHARED
/* ------------------------------------------------------------ shared build: the planner is a thread */
static door_t sdoor;
static pthread_mutex_t sdoor_mx = PTHREAD_MUTEX_INITIALIZER;
static planner_t spl;
static volatile int spl_go;                       /* set once t0 and the plan start are known */

typedef struct { const uint8_t *p; size_t n; } sbuf;
static size_t sbuf_read(void *c, uint8_t *dst, size_t want)
{
    sbuf *s = (sbuf *)c;
    size_t n = want < s->n ? want : s->n;
    if (n) memcpy(dst, s->p, n);
    return n;
}

static int shared_send(void *ctx, const uint8_t *buf, size_t len)
{
    sbuf s;
    env_reason r;
    s.p = buf; s.n = len;
    pthread_mutex_lock(&sdoor_mx);
    r = door_write(&sdoor, (uint32_t)getpid(), ctl->planner_uid, ctx != NULL, sbuf_read, &s, len, kc_now());
    pthread_mutex_unlock(&sdoor_mx);
    return r == ENV_OK ? 0 : 1;
}

static int shared_hb(void *ctx, uint32_t seq)
{
    int r;
    (void)ctx; (void)seq;
    pthread_mutex_lock(&sdoor_mx);
    r = door_heartbeat(&sdoor, (uint32_t)getpid(), ctl->planner_uid, kc_now());
    pthread_mutex_unlock(&sdoor_mx);
    return r;
}

static void *shared_clone(void *ctx) { (void)ctx; return (void *)1; }   /* flood threads: a non-NULL context */

static void *planner_thread(void *a)
{
    sigset_t ss;
    (void)a;
    sigemptyset(&ss); sigaddset(&ss, SIGUSR1); sigaddset(&ss, SIGUSR2);
    pthread_sigmask(SIG_UNBLOCK, &ss, NULL);        /* faultctl's signals land on the planner thread only */
    while (!spl_go) kc_sleep_ms(1);
    planner_run(&spl, NULL);
    return NULL;
}
#endif

static int arm_timer(timer_t timer, uint64_t mono0_ns, uint64_t P_ns, uint32_t k)
{
    struct itimerspec it;
    uint64_t ns = mono0_ns + (uint64_t)k * P_ns;
    memset(&it, 0, sizeof it);
    it.it_value.tv_sec = (time_t)(ns / 1000000000ull); it.it_value.tv_nsec = (long)(ns % 1000000000ull);
    if (timer_settime(timer, TIMER_ABSTIME | TIMER_PRECISE, &it, NULL) == 0) return 0;
    return timer_settime(timer, TIMER_ABSTIME, &it, NULL);       /* one retry without the flag */
}

int main(void)
{
    uint64_t cps, P, t0, mono0_ns, P_ns, S_cyc, now, prev_now = 0;
    uint32_t N, next_k, last_id_committed = 0;
    int have_prev = 0, have_commit = 0, prev_run = 0, ch, co, rc;
    plant_t plant;
    plant_out po;
    plant_mode prev_mode = PLANT_HOLD;
    mbox_reader_t rdr;
    uint32_t src_seq = 0, src_gen = 0;
    uint64_t early_pulses = 0, gaps = 0;
    const double home[2] = { KC_HOME_TH1, KC_HOME_TH2 };
    double dt_nom;
    timer_t timer;
    struct sigevent ev;
    struct timespec m;
    void *rb;
    int64_t hook_omit, hook_delay;
    double hook_frac;
    uint32_t hold_epoch = 0;
    int timer_failed = 0;

    ctl = (kc_ctl_t *)kc_shm_map(KC_SHM_CTL, sizeof(kc_ctl_t), 0, 1);
    mbox = (mbox_t *)kc_shm_map(KC_SHM_MBOX, sizeof(mbox_t), 0, 1);
    rb = kc_shm_map(KC_SHM_RING, RING_HDR_SIZE, 0, 1);
    if (!ctl || !mbox || !rb) { perror("arm_ctl: map shared objects"); return 1; }
    {
        uint32_t cap = *(uint32_t *)((uint8_t *)rb + H_CAP);
        munmap(rb, RING_HDR_SIZE);
        rb = kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 0, 1);
        if (!rb) { perror("arm_ctl: map ring"); return 1; }
    }
    kc_ring_attach(&ring, rb);
    if (kc_ring_gate(&ring, ctl) != 0) { fprintf(stderr, "arm_ctl: no free slot in the ring writer table\n"); return 1; }

    cps = ctl->cps; P = ctl->period; P_ns = ctl->period_ns; N = ctl->total_releases;
    S_cyc = cps * KC_STALE_MS / 1000u;
    hook_omit = ctl->hook_omit; hook_delay = ctl->hook_delay;
    hook_frac = (double)ctl->hook_delay_frac_x1000 / 1000.0;
    dt_nom = (double)P / (double)cps;
    if (cps != kc_syscps()) { fprintf(stderr, "arm_ctl: clock constant differs from the system page\n"); return 1; }

    if (!mbox_lock_free(mbox)) {
        fprintf(stderr, "arm_ctl: the mailbox stamp or payload words are not lock-free here: refusing to run\n");
        return 1;
    }
    mbox_reader_init(&rdr);
    plant_init(&plant, home);

    if (mlockall(MCL_CURRENT | MCL_FUTURE)) perror("arm_ctl: mlockall (continuing)");
    rc = kc_set_fifo(KC_PRIO_ARM);
    if (rc) fprintf(stderr, "arm_ctl: priority %d: %s\n", KC_PRIO_ARM, strerror(rc));

#ifdef KC_SHARED
    {   /* planner as a thread: block its signals here; the thread is created, at its own low priority,
         * once t0 is known (below) */
        sigset_t ss;
        sigemptyset(&ss); sigaddset(&ss, SIGUSR1); sigaddset(&ss, SIGUSR2);
        pthread_sigmask(SIG_BLOCK, &ss, NULL);
        atomic_store(&ctl->planner_pid, (uint32_t)getpid());
        atomic_store(&ctl->planner_gen, 1u);
        door_init(&sdoor, ctl, mbox, &ring);
        memset(&spl, 0, sizeof spl);
        spl.cps = cps; spl.gen = 1;
        kc_plan_builtin(&spl.plan);
        if (ctl->plan_file[0]) {
            char why[160];
            if (kc_snap_load(&spl.plan, ctl->plan_file, 0, ctl->plan_sha, why, sizeof why) != 0) { fprintf(stderr, "arm_shared: cannot load the plan: %s\n", why); return 2; }
        }
        spl.ops.send = shared_send; spl.ops.heartbeat = shared_hb; spl.ops.clone = shared_clone; spl.ops.ctx = NULL;
        planner_install_signals(&spl);
    }
#endif

    ch = ChannelCreate(_NTO_CHF_PRIVATE);          /* only this process may connect: the planner cannot attach to it (T3) */
    co = ConnectAttach(0, 0, ch, _NTO_SIDE_CHANNEL, 0);
    if (ch == -1 || co == -1) { perror("arm_ctl: channel"); return 1; }
    SIGEV_PULSE_INIT(&ev, co, KC_PRIO_ARM, _PULSE_CODE_MINAVAIL, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer)) { perror("arm_ctl: timer_create"); return 1; }

    /* initial published state: held at home */
    atomic_store(&ctl->hold_urad[0], (int32_t)llround(plant.hold[0] * 1e6));
    atomic_store(&ctl->hold_urad[1], (int32_t)llround(plant.hold[1] * 1e6));
    atomic_store(&ctl->mode, (uint32_t)PLANT_HOLD);
    atomic_store(&ctl->hold_epoch, ++hold_epoch);
    atomic_store(&ctl->controller_pid, (uint32_t)getpid());

#ifdef KC_SHARED
    {   /* the planner thread is created (parked) BEFORE t0 is chosen, so the shared baseline pays no setup cost in its first release */
        pthread_attr_t at;
        struct sched_param sp;
        pthread_t th;
        pthread_attr_init(&at);
        pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&at, SCHED_FIFO);
        memset(&sp, 0, sizeof sp); sp.sched_priority = KC_PRIO_PLANNER;
        pthread_attr_setschedparam(&at, &sp);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, planner_thread, NULL) != 0) { perror("arm_shared: planner thread"); return 1; }
        kc_sleep_ms(20);                             /* let it park */
    }
#endif
    /* t0: release 0 is 5 ms from now on both clocks, chosen after ALL setup of both builds.  The cycles value is read BEFORE
     * the monotonic one, so the timer cannot fire before the cycles schedule says the release is due. */
    {
        uint64_t c = ClockCycles();
        clock_gettime(CLOCK_MONOTONIC, &m);
        t0 = c + cps * 5 / 1000u;
        mono0_ns = (uint64_t)m.tv_sec * 1000000000ull + (uint64_t)m.tv_nsec + 5000000ull;
    }
    *(uint64_t *)(ring.base + H_T0) = t0;
    kc_ev(&ring, EV_TRIAL, t0, ctl->seed, 0, ctl->trial_fp);
    atomic_store_explicit(&ctl->t0, t0, memory_order_release);
#ifdef KC_SHARED
    spl.plan_start = t0 + cps / 2u;                  /* the plan starts 0.5 s into the run, as in the host sim */
    atomic_store(&ctl->plan_start_cyc, spl.plan_start); atomic_store(&ctl->plan_start_gen, 1u);   /* the injector binds a phase to it */
    atomic_thread_fence(memory_order_seq_cst);
    spl_go = 1;
#endif

    next_k = 0;
    if (arm_timer(timer, mono0_ns, P_ns, 0) != 0) { perror("arm_ctl: timer_settime (release 0)"); timer_failed = 1; }
    while (!timer_failed) {
        struct _pulse pulse;
        uint32_t id, j, gen;
        plant_sp sp, *spp = NULL;
        plant_out ao;
        mbox_payload_t p;
        mbox_status st;
        uint64_t stamp;
        uint8_t mode;
        int16_t am[2];

        if (MsgReceivePulse(ch, &pulse, sizeof pulse, NULL) == -1) { if (errno == EINTR) continue; perror("arm_ctl: pulse"); break; }
        now = ClockCycles();                              /* the SAMPLE time of this release */
        atomic_fetch_add_explicit(&ctl->commit_seq, 1u, memory_order_seq_cst);     /* odd: a release is in progress */

        /* the current release ID, from the one clock */
        id = now >= t0 ? (uint32_t)((now - t0) / P) : 0u;
        if (id < next_k) { id = next_k; early_pulses++; }      /* the pulse came before the cycles say it is due */
        if (id >= N) {
            for (j = next_k; j < N; j++) kc_missed(&ring, j, now, (uint8_t)atomic_load_explicit(&ctl->cur_gen, memory_order_relaxed));
            atomic_fetch_add_explicit(&ctl->commit_seq, 1u, memory_order_seq_cst);
            break;
        }
        gen = atomic_load_explicit(&ctl->cur_gen, memory_order_seq_cst);
        for (j = next_k; j < id; j++) { kc_missed(&ring, j, now, (uint8_t)gen); gaps++; }

        /* the plant runs on for the measured sample-to-sample time under the output held in the actuator register */
        if (have_prev) {
            memset(&ao, 0, sizeof ao);
            ao.out[0] = (double)atomic_load_explicit(&ctl->act_out_mrad[0], memory_order_seq_cst) * 1e-3;
            ao.out[1] = (double)atomic_load_explicit(&ctl->act_out_mrad[1], memory_order_seq_cst) * 1e-3;
            plant_integrate(&plant, &ao, (double)(now - prev_now) / (double)cps);
        }

        memset(&p, 0, sizeof p);
        st = mbox_poll(&rdr, mbox, now, gen, S_cyc, &p);
        if (atomic_load_explicit(&ctl->cur_gen, memory_order_seq_cst) != gen) {
            /* the supervisor fenced between the generation read and the poll: nothing read under the old generation is used */
            gen = atomic_load_explicit(&ctl->cur_gen, memory_order_seq_cst);
            st = MBOX_NONE;
            memset(&p, 0, sizeof p);
        }
        if (st == MBOX_FRESH || st == MBOX_LAST_GOOD) {
            sp.gen = p.gen;
            sp.target[0] = p.th_urad[0] * 1e-6; sp.target[1] = p.th_urad[1] * 1e-6;
            sp.vel = p.vel_req * 1e-3; sp.acc = p.acc_req * 1e-3;
            spp = &sp;
        }
        plant_control(&plant, spp, dt_nom, &po);

        /* tell the door where the arm is (it reads these; hostsim does the same each release) */
        if (po.mode == PLANT_HOLD && prev_mode != PLANT_HOLD) {
            atomic_store_explicit(&ctl->hold_urad[0], (int32_t)llround(plant.hold[0] * 1e6), memory_order_relaxed);
            atomic_store_explicit(&ctl->hold_urad[1], (int32_t)llround(plant.hold[1] * 1e6), memory_order_relaxed);
            atomic_store_explicit(&ctl->hold_epoch, ++hold_epoch, memory_order_release);
        }
        atomic_store_explicit(&ctl->mode, (uint32_t)po.mode, memory_order_release);
        if (po.mode != prev_mode)            /* a fixed string, no formatting: nothing printf-like in the loop */
            kc_mark_lit(2, po.mode == PLANT_RUN ? "KC MODE_RUN" : (po.mode == PLANT_BRAKE ? "KC MODE_BRAKE" : "KC MODE_HOLD"));
        prev_mode = po.mode;

        /* provenance: which command this RUN commit is sourced from */
        if (po.mode == PLANT_RUN && (prev_run == 0 || p.seq != src_seq || p.gen != src_gen)) {
            kc_src(&ring, p.seq, (uint8_t)p.gen, p.stamp, id);
            src_seq = p.seq; src_gen = p.gen;
        }
        prev_run = (po.mode == PLANT_RUN);

        mode = po.mode == PLANT_RUN ? M_RUN : (po.mode == PLANT_BRAKE ? M_BRAKE : M_HOLD);
        /* T2 hook: delay this commit past its deadline (short of the next release) */
        if (hook_delay >= 0 && (int64_t)id == hook_delay) {
            uint64_t until = t0 + (uint64_t)id * P + (uint64_t)(hook_frac * (double)P);
            while (ClockCycles() < until) { }
        }
        /* The commit.  The output goes into the actuator register (the plant's input, quantised exactly as the ring records
         * it), the store is ordered before the clock read, and that read is the commit stamp.  The T2 omit hook skips the
         * publication itself: no store, no stamp, no record, so the plant carries on under the previous output. */
        if (hook_omit >= 0 && (int64_t)id == hook_omit) {
            stamp = ClockCycles();
        } else {
            am[0] = ring_sat16(po.out[0] * 1e3); am[1] = ring_sat16(po.out[1] * 1e3);
            atomic_store_explicit(&ctl->act_out_mrad[0], am[0], memory_order_seq_cst);
            atomic_store_explicit(&ctl->act_out_mrad[1], am[1], memory_order_seq_cst);
            atomic_store_explicit(&ctl->act_seq, id + 1u, memory_order_seq_cst);
            stamp = kc_stamp_after_store();
            kc_sample(&ring, id, now, (uint8_t)gen);
            kc_commit(&ring, id, stamp, po.out, plant.th, plant.om, (uint8_t)gen, mode, (uint8_t)po.src_gen);
        }
        have_prev = 1; prev_now = now;
        have_commit = 1; last_id_committed = id;

        /* telemetry mirror (plain stores) and the clamp counter */
        atomic_store_explicit(&ctl->th_urad[0], (int32_t)llround(plant.th[0] * 1e6), memory_order_relaxed);
        atomic_store_explicit(&ctl->th_urad[1], (int32_t)llround(plant.th[1] * 1e6), memory_order_relaxed);
        atomic_store_explicit(&ctl->om_1e4[0], (int32_t)llround(plant.om[0] * 1e4), memory_order_relaxed);
        atomic_store_explicit(&ctl->om_1e4[1], (int32_t)llround(plant.om[1] * 1e4), memory_order_relaxed);
        atomic_store_explicit(&ctl->last_stamp, stamp, memory_order_relaxed);
        atomic_store_explicit(&ctl->last_id, id, memory_order_relaxed);
        atomic_store_explicit(ring.clamp, plant.clamp_count, memory_order_relaxed);

        next_k = id + 1;
        atomic_fetch_add_explicit(&ctl->commit_seq, 1u, memory_order_seq_cst);     /* even: nothing in progress */
        if (next_k >= N) break;
        if (arm_timer(timer, mono0_ns, P_ns, next_k) != 0) { perror("arm_ctl: timer_settime"); timer_failed = 1; }
    }

    atomic_store_explicit(ring.clamp, plant.clamp_count, memory_order_relaxed);
    atomic_store_explicit(&ctl->done, 1u, memory_order_release);
    if (timer_failed) fprintf(stderr, "arm_ctl: the release timer could not be re-armed: the run stops here (the missing releases make it fail)\n");
    fprintf(stderr, "arm_ctl: run finished (last committed %u of %u; early pulses %llu; gap events %llu)\n",
            have_commit ? (unsigned)last_id_committed : 0u, (unsigned)N, (unsigned long long)early_pulses, (unsigned long long)gaps);
    return 0;
}
