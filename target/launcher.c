/* launcher: root, starts a run and exits (SPEC section 6).  QNX 8.0 only.
 *
 * It creates the shared objects (mode 0600, trusted uid: the planner's uid cannot open them),
 * writes the run header of the evidence ring and the run parameters into the control block, then starts
 * logd, the supervisor, the resource manager and finally the controller, and leaves.  The planner is
 * started by the supervisor, so the priority ceiling and the resource limits the planner gets live in
 * one place (supervisor.c) and generation 2 gets exactly generation 1's.
 *
 *   launcher --run-id ID [--build bounded|shared] [--period-ms 10] [--duration-s 60] [--seed 1]
 *            [--plan FILE] [--bindir DIR] [--rundir DIR] [--planner-uid 1001]
 *            [--fault none|kill|hang|flood] [--fault-phase NAME] [--fault-offset-ms MS] [--fault-at-s S]
 *                     (the fault SCHEDULE only: it goes into the plan fingerprint of the TRIAL event, so
 *                      a matrix can check that two builds ran matched trials; faultctl injects the fault)
 *            [--hook-omit ID] [--hook-delay ID [--hook-delay-frac F]]     (T2 detector hooks)
 *            [--t3]                                                        (planner runs the T3 attempts)
 *            [--telemetry-port PORT]                                       (start the 10 Hz TCP stream)
 *            [--manifest FILE]  the trial manifest (kc_manifest.h) gives run id, build, period, duration, seed and fault; refused
 *                               here: those flags, and in a scored manifest every test hook.  [--door NAME] mutant door binary (test).
 *            [--abuse 1..6]  test only: 2 s into the plan the planner runs a fork bomb (1), a thread bomb (2), a memory hog (3), a RAM fill
 *                               through /dev/shmem (4), a timer storm (5) or early invalid writes from a second thread (6)
 *            [--repeat]       demo only: the plan starts over when it ends */
#include <sys/wait.h>
#include <sys/stat.h>
#include "kc_qnx.h"
#include "kc_plan.h"
#include "kc_snap.h"

static pid_t start_child(const char *bindir, const char *rundir, const char *runid, const char *name, const char *exe, const char *arg)
{
    pid_t pid = fork();
    if (pid == 0) {
        char path[200], log[240];
        int fd;
        setsid();
        snprintf(path, sizeof path, "%s/%s", bindir, exe);
        snprintf(log, sizeof log, "%s/%s.%s.log", rundir, runid, name);
        fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd != -1) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        fd = open("/dev/null", O_RDONLY);
        if (fd != -1) { dup2(fd, 0); if (fd > 2) close(fd); }
        for (fd = 3; fd < 64; fd++) close(fd);
        if (arg) execl(path, name, arg, (char *)NULL); else execl(path, name, (char *)NULL);
        _exit(127);
    }
    return pid;
}

int main(int argc, char **argv)
{
    const char *run_id = NULL, *bindir = "/data/kc/bin", *rundir = "/data/kc/runs", *plan_file = NULL;
    const char *fault_name = "none", *fault_phase = NULL, *build_name = "bounded";
    double period_ms = 10.0, duration_s = 60.0, fault_off = 0.0, fault_at = -1.0, hook_frac = 0.6;
    long hook_omit = -1, hook_delay = -1;
    uint32_t seed = 1, planner_uid = 1001;
    int t3 = 0, i, fault = FT_NONE, build;
    const char *tele_port = NULL, *manifest_path = NULL, *door_name = "envelope_rm";
    char m_run[32], m_build[16], m_fault[16], m_phase[16];
    uint8_t m_sha[32];
    int have_manifest = 0, m_scored = 0;
    uint32_t abuse = 0;
    int repeat = 0;
    kc_ctl_t *ctl;
    mbox_t *mb;
    uint8_t *rb;
    uint32_t cap, N;
    uint64_t cps = kc_syscps();
    kc_plan plan;
    envelope_cfg cfg;
    char label[96];

    for (i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--run-id") && v) { run_id = v; i++; }
        else if (!strcmp(a, "--build") && v) { build_name = v; i++; }
        else if (!strcmp(a, "--period-ms") && v) { period_ms = atof(v); i++; }
        else if (!strcmp(a, "--duration-s") && v) { duration_s = atof(v); i++; }
        else if (!strcmp(a, "--seed") && v) { seed = (uint32_t)strtoul(v, NULL, 10); i++; }
        else if (!strcmp(a, "--plan") && v) { plan_file = v; i++; }
        else if (!strcmp(a, "--bindir") && v) { bindir = v; i++; }
        else if (!strcmp(a, "--rundir") && v) { rundir = v; i++; }
        else if (!strcmp(a, "--planner-uid") && v) { planner_uid = (uint32_t)strtoul(v, NULL, 10); i++; }
        else if (!strcmp(a, "--fault") && v) { fault_name = v; i++; }
        else if (!strcmp(a, "--fault-phase") && v) { fault_phase = v; i++; }
        else if (!strcmp(a, "--fault-offset-ms") && v) { fault_off = atof(v); i++; }
        else if (!strcmp(a, "--fault-at-s") && v) { fault_at = atof(v); i++; }
        else if (!strcmp(a, "--hook-omit") && v) { hook_omit = atol(v); i++; }
        else if (!strcmp(a, "--hook-delay") && v) { hook_delay = atol(v); i++; }
        else if (!strcmp(a, "--hook-delay-frac") && v) { hook_frac = atof(v); i++; }
        else if (!strcmp(a, "--telemetry-port") && v) { tele_port = v; i++; }
        else if (!strcmp(a, "--t3")) t3 = 1;
        else if (!strcmp(a, "--manifest") && v) { manifest_path = v; i++; }
        else if (!strcmp(a, "--door") && v) { door_name = v; i++; }
        else if (!strcmp(a, "--abuse") && v) { abuse = (uint32_t)strtoul(v, NULL, 10); i++; }
        else if (!strcmp(a, "--repeat")) repeat = 1;
        else { fprintf(stderr, "launcher: unknown argument %s\n", a); return 2; }
    }
    if (manifest_path) {
        kc_manifest mf;
        char err[96];
        int a_;
        static const char *const trial_flags[] = { "--run-id", "--build", "--period-ms", "--duration-s", "--seed", "--fault", "--fault-phase",
                                                   "--fault-offset-ms", "--fault-at-s", "--plan" };
        static const char *const hook_flags[] = { "--hook-omit", "--hook-delay", "--hook-delay-frac", "--abuse", "--repeat", "--t3", "--planner-uid", "--door" };
        for (a_ = 1; a_ < argc; a_++) {
            unsigned q;
            for (q = 0; q < sizeof trial_flags / sizeof trial_flags[0]; q++)
                if (!strcmp(argv[a_], trial_flags[q])) { fprintf(stderr, "launcher: %s comes from the manifest, not the command line\n", argv[a_]); return 2; }
        }
        if (kc_manifest_load(&mf, manifest_path, err, sizeof err) != 0) { fprintf(stderr, "launcher: manifest %s: %s\n", manifest_path, err); return 2; }
        if (mf.scored)
            for (a_ = 1; a_ < argc; a_++) {
                unsigned q;
                for (q = 0; q < sizeof hook_flags / sizeof hook_flags[0]; q++)
                    if (!strcmp(argv[a_], hook_flags[q])) { fprintf(stderr, "launcher: %s is refused in a scored run\n", argv[a_]); return 2; }
            }
        snprintf(m_run, sizeof m_run, "%s", mf.run_id); run_id = m_run;
        snprintf(m_build, sizeof m_build, "%s", mf.build); build_name = m_build;
        snprintf(m_fault, sizeof m_fault, "%s", mf.fault); fault_name = m_fault;
        snprintf(m_phase, sizeof m_phase, "%s", mf.phase); fault_phase = mf.phase[0] ? m_phase : NULL;
        period_ms = mf.period_ms; duration_s = mf.duration_s; seed = mf.seed; fault_off = mf.offset_ms;
        memcpy(m_sha, mf.sha, 32); have_manifest = 1; m_scored = mf.scored;
    }
    if (!run_id || !ring_text_ok(run_id, 31)) { fprintf(stderr, "launcher: --run-id missing or not acceptable (printable ASCII, up to 31 characters, never the verdict phrase)\n"); return 2; }
    if (!strcmp(build_name, "bounded")) build = KC_BUILD_BOUNDED;
    else if (!strcmp(build_name, "shared")) build = KC_BUILD_SHARED;
    else { fprintf(stderr, "launcher: --build bounded|shared\n"); return 2; }
    if (!strcmp(fault_name, "kill")) fault = FT_KILL;
    else if (!strcmp(fault_name, "hang")) fault = FT_HANG;
    else if (!strcmp(fault_name, "flood")) fault = FT_FLOOD;
    else if (!strcmp(fault_name, "freeze")) fault = FT_FREEZE;
    else fault = FT_NONE;
    if (geteuid() != 0) { fprintf(stderr, "launcher: must run as root\n"); return 1; }

    kc_plan_builtin(&plan);
    if (plan_file && kc_plan_load(&plan, plan_file) != 0) { fprintf(stderr, "launcher: cannot read plan %s\n", plan_file); return 2; }

    {
        uint64_t period_ns = (uint64_t)(period_ms * 1e6 + 0.5);
        uint64_t period_cyc = (uint64_t)((double)cps * (double)period_ns / 1e9 + 0.5);
        if (kc_ring_capacity(duration_s, period_ns, &N, &cap) != 0) {
            fprintf(stderr, "launcher: duration %g s at period %g ms is outside what the evidence ring can hold (releases up to %.0f, 0.1 to 3600 s)\n", duration_s, period_ms, KC_MAX_RELEASES);
            return 2;
        }

        shm_unlink(KC_SHM_CTL); shm_unlink(KC_SHM_MBOX); shm_unlink(KC_SHM_RING);
        ctl = (kc_ctl_t *)kc_shm_map(KC_SHM_CTL, sizeof(kc_ctl_t), 1, 1);
        mb = (mbox_t *)kc_shm_map(KC_SHM_MBOX, sizeof(mbox_t), 1, 1);
        rb = (uint8_t *)kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 1, 1);
        if (!ctl || !mb || !rb) { perror("launcher: create shared objects"); return 1; }
        memset(ctl, 0, sizeof *ctl);
        mbox_init(mb);
        memset(rb + RING_HDR_SIZE, 0xff, (size_t)cap * RING_REC_SIZE);     /* 0xFF kind byte = slot not written */

        ctl->cps = cps;
        ctl->period = period_cyc;
        ctl->period_ns = period_ns;
        ctl->total_releases = N;
        ctl->build = (uint32_t)build;
        ctl->planner_uid = planner_uid; ctl->planner_gid = planner_uid;
        ctl->seed = seed;
        ctl->trial_fp = kc_plan_fingerprint(&plan, fault, fault_phase, fault_off, fault_at);
        ctl->hook_omit = hook_omit; ctl->hook_delay = hook_delay;
        ctl->hook_delay_frac_x1000 = (uint32_t)(hook_frac * 1000.0 + 0.5);
        ctl->t3_self_test = (uint32_t)t3;
        ctl->abuse = abuse; ctl->repeat = (uint32_t)repeat;
        if (have_manifest) { memcpy(ctl->manifest_sha, m_sha, 32); ctl->scored = (uint32_t)m_scored; }
        ctl->launcher_pid = (uint32_t)getpid();
        snprintf(ctl->bindir, sizeof ctl->bindir, "%s", bindir);
        snprintf(ctl->rundir, sizeof ctl->rundir, "%s", rundir);
        /* Q7 item 9, Q8 item 3: the planner and the shared build's controller get the plan the launcher LOADED, not the file again.  The
         * snapshot goes into a root-owned directory the planner can read and cannot write, is created with O_EXCL|O_NOFOLLOW, and its
         * sha256 is checked by whoever loads it.  A directory with the wrong owner or mode refuses the run. */
        if (plan_file) {
            char snap[sizeof ctl->plan_file], why[160];
            if (kc_snap_prepare_dir(KC_SNAP_DIR, 0, why, sizeof why) != 0 ||
                kc_snap_write(KC_SNAP_DIR, run_id, &plan, 0, snap, sizeof snap, ctl->plan_sha, why, sizeof why) != 0) {
                fprintf(stderr, "launcher: no plan snapshot: %s\n", why);
                return 1;
            }
            snprintf(ctl->plan_file, sizeof ctl->plan_file, "%s", snap);
        } else ctl->plan_file[0] = 0;
        {   /* the plan as loaded now, for the telemetry header (never re-read from the file later) */
            char nm[40] = "builtin";
            if (plan_file) {
                const char *b = strrchr(plan_file, '/'), *s;
                int k = 0;
                b = b ? b + 1 : plan_file;
                for (s = b; *s && k < (int)sizeof nm - 1; s++) nm[k++] = (char)(((*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || *s == '.' || *s == '_' || *s == '-') ? *s : '_');
                nm[k] = 0;
            }
            if (kc_plan_json(&plan, nm, ctl->plan_json, sizeof ctl->plan_json) < 0) { fprintf(stderr, "launcher: the plan does not fit the telemetry header\n"); return 2; }
        }
        snprintf(ctl->run_id, sizeof ctl->run_id, "%s", run_id);
        atomic_store(&ctl->cur_gen, 1u);

        envelope_cfg_default(&cfg, cps);
        memcpy(rb + H_MAGIC, "KCRING01", 8);
        rp32(rb + 8, RING_VERSION);
        rp32(rb + 12, RING_REC_SIZE);
        rp64(rb + H_CPS, cps);
        rp64(rb + H_T0, 0);
        rp64(rb + H_PERIOD, period_cyc);
        rp32(rb + H_NREC, 0);
        rp32(rb + H_CAP, cap);
        rp32(rb + H_DROPPED, 0);
        rp32(rb + H_TOTAL, N);
        rp64(rb + H_CLAMP, 0);
        strncpy((char *)rb + H_RUNID, run_id, 31);
        snprintf(label, sizeof label, "QNX 8.0 guest on QEMU, simulated arm, %s build", build_name);
        if (!ring_text_ok(label, 95)) { fprintf(stderr, "launcher: bad label\n"); return 1; }
        memcpy((char *)rb + H_LABEL, label, strlen(label) + 1);
        rp32(rb + H_GOAL, (uint32_t)(int32_t)llround(plan.wp[plan.n - 1].th[0] * 1e6));
        rp32(rb + H_GOAL + 4, (uint32_t)(int32_t)llround(plan.wp[plan.n - 1].th[1] * 1e6));
        rp32(rb + H_STALE, KC_STALE_MS);
        {
            double sc[12] = { KC_L1, KC_L2, KC_HALF_WIDTH, KC_BOX_X0, KC_BOX_Y0, KC_BOX_X1, KC_BOX_Y1,
                              cfg.jmin[0], cfg.jmax[0], cfg.jmin[1], cfg.jmax[1], PLANT_A_MAX };
            int q;
            for (q = 0; q < 12; q++) rpd(rb + H_SCENE + 8 * q, sc[q]);
        }
        rb[H_BUILD] = (uint8_t)build;
        rb[H_FAULT] = 0;
        rb[H_FLAGS] = KC_FLAG_TARGET | (have_manifest && m_scored ? 0x40 : 0) | (repeat ? 0x20 : 0);
    }

    if (have_manifest) {                           /* the manifest's hash goes into the ring: two events of 16 bytes each */
        kc_ring_t kr;
        uint32_t a0, b0, a1, b1;
        uint64_t c0, c1;
        kc_ring_attach(&kr, rb);
        memcpy(&a0, m_sha, 4); memcpy(&b0, m_sha + 4, 4); memcpy(&c0, m_sha + 8, 8);
        memcpy(&a1, m_sha + 16, 4); memcpy(&b1, m_sha + 20, 4); memcpy(&c1, m_sha + 24, 8);
        kc_ev(&kr, EV_MANIFEST0, kc_now(), a0, b0, c0);
        kc_ev(&kr, EV_MANIFEST1, kc_now(), a1, b1, c1);
    }
    mkdir(rundir, 0755);
    {
        char p[200];
        snprintf(p, sizeof p, "%s/%s.done", rundir, run_id);
        unlink(p);
    }

    start_child(bindir, rundir, run_id, "logd", "logd", NULL);
    start_child(bindir, rundir, run_id, "supervisor", "supervisor", NULL);
    {   /* the supervisor's ceiling probe must pass before anything else starts: a failed check refuses the run */
        int w;
        for (w = 0; w < 400 && !atomic_load(&ctl->sup_ready); w++) kc_sleep_ms(25);
        if (atomic_load(&ctl->sup_ready) != 1u) {
            uint32_t lp = atomic_load(&ctl->logd_pid);
            fprintf(stderr, "launcher: the supervisor's ceiling check %s: run %s REFUSED\n",
                    atomic_load(&ctl->sup_ready) == 2u ? "failed" : "did not answer", run_id);
            if (lp) kill((pid_t)lp, SIGKILL);
            { uint32_t sp = atomic_load(&ctl->supervisor_pid); if (sp) kill((pid_t)sp, SIGKILL); }
            return 1;
        }
    }
    if (build == KC_BUILD_BOUNDED) {
        int w;
        start_child(bindir, rundir, run_id, "envelope_rm", door_name, NULL);
        for (w = 0; w < 200 && !atomic_load(&ctl->rm_ready); w++) kc_sleep_ms(25);
        if (!atomic_load(&ctl->rm_ready)) { fprintf(stderr, "launcher: envelope_rm did not come up\n"); return 1; }
        if (tele_port) start_child(bindir, rundir, run_id, "telemetry", "telemetry", tele_port);
        start_child(bindir, rundir, run_id, "arm_ctl", "arm_ctl", NULL);
    } else {
        if (tele_port) start_child(bindir, rundir, run_id, "telemetry", "telemetry", tele_port);
        start_child(bindir, rundir, run_id, "arm_shared", strcmp(door_name, "envelope_rm") ? door_name : "arm_shared", NULL);    /* --door names a mutant controller here */
    }
    printf("launcher: run %s started (%s build)\n", run_id, build_name);
    return 0;
}
