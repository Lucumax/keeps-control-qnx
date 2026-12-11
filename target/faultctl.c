/* faultctl: injects the faults of SPEC section 7 and the test hooks.  QNX 8.0 only, root.
 *
 *   faultctl [--at-ms MS] kill-planner   SIGKILL to the planner (shared build: to the process that hosts it), sent by the supervisor
 *   faultctl [--at-ms MS] hang           SIGUSR2: the planner spins forever, alive and silent
 *   faultctl [--at-ms MS] flood          SIGUSR1: the planner floods the door for a bit over 20 s
 *   faultctl rogue                       a client under another uid writes to /dev/arm/cmd (T4)
 *   faultctl clock                       print the guest's cycle counter and its rate (no run needed)
 *   faultctl status                      who is registered, what the supervisor sees
 *   faultctl --manifest FILE             the manifest (kc_manifest.h) names the fault, the phase and the offset; its sha256 must equal
 *                                        the one the launcher put in the ring (else refused).  The injector watches the door's last
 *                                        accepted command: the first command of the named phase is the phase observed (the phase
 *                                        index counts changes of the commanded target); the request is made offset_ms after that
 *                                        command's acceptance stamp.  PHASE_OBS records what was seen.
 *
 * --at-ms waits until MS milliseconds after release 0 (the run's t0) before acting.  The request is
 * stamped (FAULT_REQ) and reported; it is never the fault onset: the supervisor's or the door's own
 * observation is (SPEC 6.2). */
#include <sys/wait.h>
#include "kc_qnx.h"

int main(int argc, char **argv)
{
    kc_ctl_t *ctl;
    void *rb;
    kc_ring_t ring;
    const char *cmd = NULL, *manifest = NULL;
    double at_ms = -1.0;
    int i, shared;
    uint32_t obs_gen = 0;                  /* the generation of the command the phase was observed in (manifest mode); 0 = the current one */

    if (argc == 2 && !strcmp(argv[1], "clock")) {   /* the guest's cycle counter and its rate, for the host-gap monitor (Q4 item A); needs no run */
        /* Q7 item 8: the counter, its nominal rate, the guest's own CLOCK_MONOTONIC read right after (the timer rate = how fast that clock runs
         * against the counter) and the boot identity (the syspage's boot time: it changes when the guest is rebooted) */
        struct timespec gm;
        unsigned long long cyc = (unsigned long long)kc_now();
        clock_gettime(CLOCK_MONOTONIC, &gm);
        printf("clock %llu %llu %llu %llu\n", cyc, (unsigned long long)kc_syscps(),
               (unsigned long long)gm.tv_sec * 1000000000ull + (unsigned long long)gm.tv_nsec, (unsigned long long)SYSPAGE_ENTRY(qtime)->boot_time);
        return 0;
    }
    ctl = (kc_ctl_t *)kc_shm_map(KC_SHM_CTL, sizeof(kc_ctl_t), 0, 1);
    rb = kc_shm_map(KC_SHM_RING, RING_HDR_SIZE, 0, 1);
    if (!ctl || !rb) { fprintf(stderr, "faultctl: no run is active (cannot open the shared objects; root only)\n"); return 1; }
    {
        uint32_t cap = *(uint32_t *)((uint8_t *)rb + H_CAP);
        munmap(rb, RING_HDR_SIZE);
        rb = kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 0, 1);
        if (!rb) { perror("faultctl: map ring"); return 1; }
    }
    kc_ring_attach(&ring, rb);
    if (kc_ring_gate(&ring, ctl) != 0) { fprintf(stderr, "faultctl: no free slot in the ring writer table\n"); return 1; }
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--at-ms") && i + 1 < argc) at_ms = atof(argv[++i]);
        else if (!strcmp(argv[i], "--manifest") && i + 1 < argc) manifest = argv[++i];
        else cmd = argv[i];
    }
    if (manifest) {
        kc_manifest mf;
        char err[96];
        int want, polls = 0;
        uint32_t last_seq = 0;
        kc_plan plan;
        uint64_t seen_stamp = 0, fire_at, t0;
        if (cmd || at_ms >= 0.0) { fprintf(stderr, "faultctl: --manifest replaces the command and --at-ms\n"); return 2; }
        if (kc_manifest_load(&mf, manifest, err, sizeof err) != 0) { fprintf(stderr, "faultctl: manifest %s: %s\n", manifest, err); return 2; }
        if (memcmp(mf.sha, (const void *)ctl->manifest_sha, 32) != 0) { fprintf(stderr, "faultctl: the manifest file is not the one the launcher recorded: REFUSED\n"); return 3; }
        if (!strcmp(mf.fault, "none")) { printf("faultctl: manifest says no fault\n"); return 0; }
        want = kc_manifest_phase_index(mf.phase);
        if (want < 0) { fprintf(stderr, "faultctl: unknown phase %s\n", mf.phase); return 2; }
        kc_plan_builtin(&plan);
        while ((t0 = atomic_load_explicit(&ctl->t0, memory_order_acquire)) == 0) kc_sleep_ms(5);
        /* Watch the door's last accepted command.  The phase is the plan's own waypoint (Q5 item 2): the command's own timestamp, taken
         * against the generation's plan start, names the waypoint it was composed for, and its target must be that waypoint's.  Counting
         * changes of the target is not used: an extra accepted target, or two waypoints with one target (approach and lift), must not
         * move the phase. */
        for (;;) {
            uint32_t g0, g1, sq, gn, pg;
            int32_t th[2];
            uint64_t st, ts, ps;
            const kc_wp *w;
            int widx;
            if (kc_now() > t0 + (uint64_t)(mf.duration_s * (double)ctl->cps)) { fprintf(stderr, "faultctl: phase %s never observed before the end of the run\n", mf.phase); return 4; }
            g0 = atomic_load_explicit(&ctl->cmd_gate, memory_order_seq_cst);
            th[0] = atomic_load(&ctl->cmd_th_urad[0]); th[1] = atomic_load(&ctl->cmd_th_urad[1]);
            st = atomic_load(&ctl->cmd_stamp); sq = atomic_load(&ctl->cmd_seq); gn = atomic_load(&ctl->cmd_gen); ts = atomic_load(&ctl->cmd_ts);
            g1 = atomic_load_explicit(&ctl->cmd_gate, memory_order_seq_cst);
            if ((g0 & 1u) || g0 != g1 || sq == 0 || sq == last_seq) { kc_sleep_ms(1); polls++; continue; }
            last_seq = sq;
            ps = atomic_load(&ctl->plan_start_cyc); pg = atomic_load(&ctl->plan_start_gen);
            if (pg != gn || ts < ps) continue;                          /* a command of another generation than the plan start we know: not judged */
            w = kc_plan_at(&plan, (double)(ts - ps) / (double)ctl->cps);
            widx = (int)(w - plan.wp);
            if (widx == want && th[0] == (int32_t)llround(w->th[0] * 1e6) && th[1] == (int32_t)llround(w->th[1] * 1e6)) {
                seen_stamp = st; obs_gen = gn;
                kc_evm(&ring, EV_PHASE_OBS, st, (uint32_t)(widx + 1), sq, (uint64_t)(uint32_t)th[0] | ((uint64_t)(uint32_t)th[1] << 32));
                break;
            }
            if (widx > want) { fprintf(stderr, "faultctl: phase %s passed unobserved\n", mf.phase); return 4; }
        }
        fire_at = seen_stamp + (uint64_t)(mf.offset_ms * (double)ctl->cps / 1000.0);
        printf("faultctl: phase %s observed (command %u, generation %u), %s after %.1f ms\n", mf.phase, (unsigned)last_seq, (unsigned)obs_gen, mf.fault, mf.offset_ms);
        fflush(stdout);
        while (kc_now() < fire_at) { if (fire_at - kc_now() > ctl->cps / 200u) kc_sleep_ms(2); }
        cmd = !strcmp(mf.fault, "kill") ? "kill-planner" : mf.fault;
        (void)polls;
    }
    if (!cmd) { fprintf(stderr, "usage: faultctl [--at-ms MS] kill-planner|hang|flood|rogue|status\n"); return 2; }
    shared = ctl->build == KC_BUILD_SHARED;

    if (!strcmp(cmd, "status")) {
        printf("run %s build %s generation %u planner pid %u controller pid %u supervisor pid %u door pid %u done %u\n",
               ctl->run_id, shared ? "shared" : "bounded", (unsigned)atomic_load(&ctl->cur_gen),
               (unsigned)atomic_load(&ctl->planner_pid), (unsigned)atomic_load(&ctl->controller_pid),
               (unsigned)atomic_load(&ctl->supervisor_pid), (unsigned)atomic_load(&ctl->rm_pid), (unsigned)atomic_load(&ctl->done));
        return 0;
    }

    if (strcmp(cmd, "kill-planner") && strcmp(cmd, "hang") && strcmp(cmd, "flood") && strcmp(cmd, "rogue")) {
        fprintf(stderr, "faultctl: unknown command %s\n", cmd);
        return 2;
    }

    if (at_ms >= 0.0) {
        uint64_t t0, until;
        while ((t0 = atomic_load_explicit(&ctl->t0, memory_order_acquire)) == 0) kc_sleep_ms(5);
        until = t0 + (uint64_t)(at_ms * (double)ctl->cps / 1000.0);
        while (kc_now() < until) {
            uint64_t left = until - kc_now();
            if (left > ctl->cps / 200u) kc_sleep_ms(2);        /* the last few ms are a spin so the request is near the time asked */
            if (kc_now() >= until) break;
        }
    }

    if (!strcmp(cmd, "rogue")) {
        pid_t c = fork();
        if (c == 0) {
            int fd;
            ssize_t w;
            env_cmd k;
            uint8_t buf[ENV_MSG_MAX];
            if (setgid(1002) || setuid(1002)) _exit(3);
            fd = open(KC_DEV_CMD, O_WRONLY);
            if (fd == -1) { printf("rogue: open failed: %s\n", strerror(errno)); fflush(stdout); _exit(4); }
            memset(&k, 0, sizeof k);
            k.seq = 1; k.generation = atomic_load(&ctl->cur_gen);   /* a well-formed command, claiming the right generation */
            k.timestamp = ClockCycles();
            k.target_urad[0] = 520000; k.target_urad[1] = -1340000; k.vel_req = 800; k.acc_req = 3000;
            w = write(fd, buf, env_encode(&k, buf));
            printf("rogue: uid %d pid %d write returned %ld errno %d (%s)\n", (int)getuid(), (int)getpid(), (long)w, w < 0 ? errno : 0, w < 0 ? strerror(errno) : "accepted");
            fflush(stdout);
            _exit(w < 0 ? 0 : 5);
        } else {
            int st;
            waitpid(c, &st, 0);
            printf("rogue: client exit status %d (0 = it was refused)\n", WEXITSTATUS(st));
            return WEXITSTATUS(st);
        }
    }

    {
        /* The request goes to the supervisor, which acts only if the generation named is still the current one (Q4 item 7);
         * faultctl stamps FAULT_REQ and reports what the supervisor answered. */
        uint32_t ft = !strcmp(cmd, "kill-planner") ? FT_KILL : (!strcmp(cmd, "hang") ? FT_HANG : FT_FLOOD);
        uint32_t gen = obs_gen ? obs_gen : atomic_load(&ctl->cur_gen), seq, res = 99;      /* Q5 item 7: the generation the phase was OBSERVED in */
        uint64_t now = kc_now(), wait_end;
        kc_evm(&ring, EV_FAULT_REQ, now, ft, 0, 0);
        if (ft == FT_FLOOD) atomic_store(&ctl->flood_req_stamp, now);
        printf("faultctl: %s: requested of the supervisor for generation %u (%s)\n", cmd, (unsigned)gen,
               shared ? "arm_shared, the process that hosts the planner thread" : "planner");
        fflush(stdout);
        atomic_store(&ctl->fault_req_type, ft);
        atomic_store(&ctl->fault_req_gen, gen);
        seq = atomic_load(&ctl->fault_req_seq) + 1u;
        atomic_store_explicit(&ctl->fault_req_seq, seq, memory_order_release);
        wait_end = kc_now() + 3 * ctl->cps;
        while (kc_now() < wait_end) {
            if (atomic_load_explicit(&ctl->fault_ack_seq, memory_order_acquire) == seq) { res = atomic_load(&ctl->fault_ack_res); break; }
            kc_sleep_ms(1);
        }
        printf("faultctl: supervisor answered %u (0 done, 1 refused: not the current generation, 2 no target, 3 signal failed, 99 no answer)\n", (unsigned)res);
        return res == 0 ? 0 : 1;
    }
}
