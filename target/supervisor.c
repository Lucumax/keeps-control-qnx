/* supervisor: the trusted watcher of the planner (SPEC section 6, 6.1 items 5 to 7, 6.2).
 * QNX 8.0 only.
 *
 * Bounded build: it starts the planner (a child process under the planner uid, at the priority
 * ceiling and with the resource limits in kc_planner_limits), and watches it two ways:
 *   death      waitpid(WNOHANG) every 2 ms; the clock is read at once when it returns, and that stamp is the
 *              fault onset t_f (before anything is printed);
 *   hang       the door stamps each heartbeat; the first heartbeat missed is the deadline (last heartbeat plus 75 ms),
 *              and the onset t_f is that deadline, not the instant the poll noticed it; the poll's own time is the
 *              DETECT stamp.
 * It fences AT DETECTION (generation advanced, planner unregistered, the old generation's commands refused
 * from then on) and only then, T_hb after the onset, kills a hung planner, checking the kill and the reap, and
 * respawns after the backoff (0 s, then 500 ms if it dies again within 10 s) and only after a VERIFIED cleanup: the
 * planner may create no processes (FORK and SPAWN are denied), and after every loss the supervisor kills and then scans for any
 * process of the planner's uid; a scan that finds one, or fails, means no respawn (the arm stays holding) and a CLEANUP event.  Before every spawn (and once before
 * the run starts) it runs the planner binary in `--ceiling-check` mode under exactly the same ability, limits and
 * uid, and records the verdict (CEILING event); a failed first probe refuses the run (sup_ready = 2).  Every one of
 * those instants is a ClockCycles() stamp in the evidence ring.
 *
 * It also performs the faults faultctl asks for (kill, hang, flood), but only against the generation faultctl names:
 * a request for a generation that is no longer the current one is refused, so an injection cannot hit a respawned planner by
 * mistake.  And when the planner is gone, every other process of the planner's uid is killed too (a fork bomb leaves
 * descendants), at each loss and at the end of the run.
 *
 * Shared build: the planner is a thread of the controller process; the supervisor can only see that
 * the process died (FAULT_OBS kill, no respawn: there is nothing to restart) or that the heartbeat
 * stopped (FAULT_OBS hang, no kill, no restart).
 *
 * The "alert" is a simulated message: one line to stderr and one ALERT record. */
#include <dirent.h>
#include <devctl.h>
#include <sys/procfs.h>
#include <sys/wait.h>
#include <sys/procmgr.h>
#include "kc_qnx.h"
#include "kc_snap.h"

static kc_ctl_t *ctl;
static kc_ring_t ring;

#define NEVER UINT64_MAX

/* The planner's resource limits: the table in kc_qnx.h, every call checked.  The same table is applied at every spawn, so
 * generation 2 gets exactly generation 1's limits.  Returns 0, or the first failing resource + 1. */
static int apply_planner_limits(void)
{
    int i;
    for (i = 0; i < KC_NLIMITS; i++) {
        struct rlimit rl;
        rl.rlim_cur = (rlim_t)kc_planner_limits[i].v; rl.rlim_max = (rlim_t)kc_planner_limits[i].v;
        if (setrlimit(kc_planner_limits[i].res, &rl) != 0) return i + 1;
    }
    return 0;
}

/* Delete files the planner's uid left in /dev/shmem (RAM): the planner can create files there and nothing else can stop it. */
static void remove_planner_shm_files(void)
{
    DIR *d = opendir("/dev/shmem");
    struct dirent *e;
    if (!d) return;
    while ((e = readdir(d)) != NULL) {
        char path[160];
        struct stat st;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "/dev/shmem/%s", e->d_name);
        if (stat(path, &st) == 0 && st.st_uid == (uid_t)ctl->planner_uid) unlink(path);
    }
    closedir(d);
}

/* Kill every process of the planner's uid (the planner's descendants included, whatever session or group they moved to).
 * Returns what the LAST scan still found: 0 = the scan saw no process of that uid at all (verified clean); more than 0 = some
 * survived eight passes; -1 = /proc, or a process in it, could not be read, so nothing is verified.  Q5 item 1: a respawn needs 0. */
static int kill_planner_uid(void)
{
    int pass, found = 1;
    for (pass = 0; pass < 8; pass++) {
        DIR *d = opendir("/proc");
        struct dirent *e;
        int unreadable = 0;
        found = 0;
        if (!d) { found = -1; kc_sleep_ms(20); continue; }      /* Q7 item 9: a failed opendir is a pass with an error: retried within the pass budget, not final */
        for (;;) {
            errno = 0;                         /* readdir returns NULL for the end AND for an error: errno is cleared right before each call */
            e = readdir(d);
            if (!e) { if (errno != 0) unreadable++; break; }
            char path[64];
            int fd;
            procfs_info info;
            pid_t p = (pid_t)atoi(e->d_name);
            if (p <= 1) continue;
            snprintf(path, sizeof path, "/proc/%d/as", (int)p);
            fd = open(path, O_RDONLY);
            if (fd == -1) { if (errno != ENOENT && errno != ESRCH) unreadable++; continue; }
            if (devctl(fd, DCMD_PROC_INFO, &info, sizeof info, NULL) != EOK) unreadable++;
            else if (info.uid == (uid_t)ctl->planner_uid && info.pid != getpid()) {
                kill(p, SIGKILL);
                found++;
            }
            close(fd);
        }
        closedir(d);                            /* an enumeration that did not finish counts as unreadable (Q6 item 4): not a clean scan */
        if (!found && unreadable) found = -1;   /* a pass with an error is not a clean pass; only a LATER pass that reads everything may verify (a process can vanish between open and devctl) */
        if (found == 0) break;
        kc_sleep_ms(20);
    }
    remove_planner_shm_files();
    return found;
}

/* Kill and VERIFY (Q5 item 1).  The result goes in the ring (CLEANUP: a = generation, b = how many survived, 0xffffffff when the scan
 * itself failed).  Returns 1 only when the scan found nothing of the planner's uid. */
static int cleanup_planner(uint32_t gen)
{
    int rem = kill_planner_uid();
    kc_evm(&ring, EV_CLEANUP, kc_now(), gen, rem < 0 ? 0xffffffffu : (uint32_t)rem, 0);
    return rem == 0;
}

/* mode 0: the planner.  mode 1: the ceiling probe (same process setup, `planner --ceiling-check`). */
static pid_t spawn_planner(uint32_t gen, uint64_t plan_start, int mode)
{
    pid_t pid = fork();
    if (pid == 0) {
        char path[160], sgen[16], sstart[32], st3[48], alog[96], sab[16], shex[65];
        char *av[16];
        int n = 0, fd, lim;
        snprintf(path, sizeof path, "%s/planner", ctl->bindir);
        snprintf(sgen, sizeof sgen, "%u", (unsigned)gen);
        snprintf(sstart, sizeof sstart, "%llu", (unsigned long long)plan_start);
        av[n++] = "planner";
        if (mode == 1) {
            av[n++] = "--ceiling-check";
        } else {
            av[n++] = "--gen"; av[n++] = sgen;
            av[n++] = "--plan-start"; av[n++] = sstart;
            if (ctl->plan_file[0]) {                      /* the snapshot and its hash (Q8 item 3); the planner refuses anything else */
                kc_snap_hex(ctl->plan_sha, shex);
                av[n++] = "--plan"; av[n++] = ctl->plan_file;
                av[n++] = "--plan-sha"; av[n++] = shex;
            }
            if (ctl->t3_self_test) {
                snprintf(st3, sizeof st3, "%u,%u", (unsigned)ctl->controller_pid, (unsigned)getppid());
                av[n++] = "--t3"; av[n++] = st3;
            }
            if (ctl->abuse && gen == 1) {                 /* the abuse is the first generation's only: the respawned planner behaves */
                snprintf(sab, sizeof sab, "%u", (unsigned)ctl->abuse);
                snprintf(alog, sizeof alog, "/tmp/kc_abuse_gen%u.txt", (unsigned)gen);
                av[n++] = "--abuse"; av[n++] = sab; av[n++] = alog;
            }
            if (ctl->repeat) av[n++] = "--repeat";
        }
        av[n] = NULL;
        /* stdio: /dev/null, or (T3 and the abuse tests) a log file the run directory owns, opened here as root; no shared
         * object is passed on */
        fd = open("/dev/null", O_RDWR);
        if (fd != -1) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        if (mode == 0 && (ctl->t3_self_test || ctl->abuse)) {
            char lp[200];
            snprintf(lp, sizeof lp, "%s/%s.planner.gen%u.log", ctl->rundir, ctl->run_id, (unsigned)gen);
            fd = open(lp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd != -1) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        }
        for (fd = 3; fd < 64; fd++) close(fd);
        kc_set_fifo(KC_PRIO_PLANNER);        /* start at the ceiling, not at the supervisor's own priority: exec keeps the priority */
        munlockall();                        /* the supervisor locks its memory; a planner that inherits that needs an ability it must not have */
        lim = apply_planner_limits();
        if (lim) _exit(124);                 /* a limit that cannot be set: no planner */
        /* The ceiling.  A non-root process may take priorities up to 63 by default; this limits the planner's uid to
         * KC_PRIO_PLANNER.  The entry carries INHERIT_YES so that it survives the exec (probes/p3_ceiling.c).
         * The list ends in a plain AID_EOL (Q4 item 2: ALLOW|EOL also granted unspecified abilities). */
        if (procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK |
                               PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_PRIORITY, 0, KC_PRIO_PLANNER,
                               PROCMGR_AID_EOL) != 0)
            _exit(errno ? errno : 122);      /* no ceiling, no planner */
        /* No process creation (Q5 item 1): the production planner needs no children.  FORK is denied here (LOCK, INHERIT_YES) and the
         * denial survives the exec; denying SPAWN here would block the exec itself (probes/p13_nofork.c), so the planner denies SPAWN as
         * its first act (planner.c) and its probe checks both. */
        if (procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_FORK,
                            PROCMGR_AID_EOL) != 0)
            _exit(119);                      /* no denial, no planner */
        setsid();                            /* its own session: no SIGCONT from the supervisor's session either way */
        if (setgid((gid_t)ctl->planner_gid) != 0 || setuid((uid_t)ctl->planner_uid) != 0) _exit(120);
        execv(path, av);
        _exit(errno > 0 && errno < 100 ? 130 + (errno % 100) : 121);   /* 130 + errno: why the exec failed */
    }
    return pid;
}

/* Run the probe; returns its exit status (0 = the ceiling, the limits and the privilege checks all hold), or 255. */
static int ceiling_probe(uint32_t gen, uint64_t cps)
{
    pid_t p = spawn_planner(gen, 0, 1);
    uint64_t end = kc_now() + 5 * cps;
    int st = 0, rc = 255;
    if (p < 0) return 254;
    for (;;) {
        pid_t w = waitpid(p, &st, WNOHANG);
        if (w == p) { rc = WIFEXITED(st) ? WEXITSTATUS(st) : 253; break; }
        if (kc_now() > end) { kill(p, SIGKILL); waitpid(p, &st, 0); rc = 252; break; }
        kc_sleep_ms(2);
    }
    kc_evm(&ring, EV_CEILING, kc_now(), gen, rc == 0 ? 1u : 0u, (uint64_t)rc);
    return rc;
}

/* The planner is gone or declared lost: FENCE.  Unregister it first (the door refuses it), advance the generation, wait out a
 * release that began before the advance (the controller bumps commit_seq to odd while it works), and only then stamp the
 * fence: nothing of an older generation is applied after that stamp. */
static int fence(uint32_t *gen)
{
    uint32_t s;
    int i, stuck;
    atomic_store_explicit(&ctl->planner_pid, 0u, memory_order_seq_cst);
    (*gen)++;
    atomic_store_explicit(&ctl->cur_gen, *gen, memory_order_seq_cst);
    s = atomic_load_explicit(&ctl->commit_seq, memory_order_seq_cst);
    for (i = 0; (s & 1u) && atomic_load_explicit(&ctl->commit_seq, memory_order_seq_cst) == s && i < 100; i++) {
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, NULL);
    }
    /* A release that began before the advance and is STILL running after the wait may yet apply an old-generation command after
     * the fence stamp: the fence cannot be published as one.  The event says so (b = 1) and the checker fails the trial (Q5 item 7). */
    stuck = (s & 1u) && atomic_load_explicit(&ctl->commit_seq, memory_order_seq_cst) == s;
    kc_evm(&ring, EV_FENCE, kc_now(), *gen, stuck ? 1u : 0u, 0);
    return !stuck;
}

static uint64_t backoff(uint64_t last_respawn, uint64_t at, uint64_t cps)
{
    if (last_respawn != NEVER && at - last_respawn < 10 * cps) at += cps / 2u;
    return at;
}

/* faultctl's request, executed here against the generation it names. */
static void handle_fault_request(int bounded, uint32_t *last_rq)
{
    uint32_t rq = atomic_load_explicit(&ctl->fault_req_seq, memory_order_acquire), res = 0, tgt;
    if (rq == *last_rq) return;
    *last_rq = rq;
    {
        uint32_t type = atomic_load(&ctl->fault_req_type), eg = atomic_load(&ctl->fault_req_gen);
        tgt = bounded ? atomic_load(&ctl->planner_pid) : atomic_load(&ctl->controller_pid);
        if (!tgt) res = 2;
        else if (bounded && (atomic_load(&ctl->planner_gen) != eg || atomic_load(&ctl->cur_gen) != eg)) res = 1;
        else if (type == FT_FLOOD && (atomic_store_explicit(&ctl->flood_auth_stamp, kc_now(), memory_order_relaxed),   /* Q5 item 3: the exposure may start only now */
                                      atomic_store_explicit(&ctl->flood_auth_gen, eg, memory_order_release), 0)) res = 3;
        else if (kill((pid_t)tgt, type == FT_KILL ? SIGKILL : (type == FT_HANG ? SIGUSR2 : SIGUSR1)) != 0) res = 3;
    }
    if (res == 0) {   /* Q7 item 3: the instant the fault was delivered, stamped here, after the delivering call returned success */
        uint32_t ft = atomic_load(&ctl->fault_req_type), eg = atomic_load(&ctl->fault_req_gen);
        kc_evm(&ring, EV_FAULT_DISPATCH, kc_now(), ft, eg, rq);
    }
    atomic_store(&ctl->fault_ack_res, res);
    atomic_store_explicit(&ctl->fault_ack_seq, rq, memory_order_release);
}

int main(void)
{
    uint64_t cps, t0, spawn_t = 0, hb_grace, hb_miss, t_hb, last_respawn = NEVER, respawn_at = NEVER, t_kill = NEVER;
    uint32_t gen = 1, planner_gen = 1, last_rq = 0;
    pid_t pid = 0;
    int hung_seen = 0, fault_seen = 0, bounded, ctl_dead = 0;
    uint64_t dead_at = 0;
    void *rb;
    int rc;

    ctl = (kc_ctl_t *)kc_shm_map(KC_SHM_CTL, sizeof(kc_ctl_t), 0, 1);
    rb = kc_shm_map(KC_SHM_RING, RING_HDR_SIZE, 0, 1);
    if (!ctl || !rb) { perror("supervisor: map shared objects"); return 1; }
    {
        uint32_t cap = *(uint32_t *)((uint8_t *)rb + H_CAP);
        munmap(rb, RING_HDR_SIZE);
        rb = kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 0, 1);
        if (!rb) { perror("supervisor: map ring"); return 1; }
    }
    kc_ring_attach(&ring, rb);
    if (kc_ring_gate(&ring, ctl) != 0) { fprintf(stderr, "supervisor: no free slot in the ring writer table\n"); return 1; }
    cps = ctl->cps;
    bounded = ctl->build == KC_BUILD_BOUNDED;
    hb_grace = cps;                                   /* a fresh planner has 1 s to send its first heartbeat */
    hb_miss = cps * KC_HB_MISS_MS / 1000u;
    t_hb = cps * KC_T_HB_MS / 1000u;
    last_rq = atomic_load(&ctl->fault_req_seq);

    if (mlockall(MCL_CURRENT | MCL_FUTURE)) perror("supervisor: mlockall (continuing)");
    rc = kc_set_fifo(KC_PRIO_SUP);
    if (rc) fprintf(stderr, "supervisor: priority %d: %s\n", KC_PRIO_SUP, strerror(rc));
    atomic_store(&ctl->supervisor_pid, (uint32_t)getpid());

    /* the ceiling check before the run starts: a failure refuses the run (the launcher does not start the controller) */
    if (bounded) {
        int pr = ceiling_probe(1, cps);
        if (pr != 0) {
            fprintf(stderr, "supervisor: CEILING CHECK FAILED (probe status %d): the run is refused\n", pr);
            atomic_store(&ctl->sup_ready, 2u);
            return 3;
        }
    }
    atomic_store(&ctl->sup_ready, 1u);

    while ((t0 = atomic_load_explicit(&ctl->t0, memory_order_acquire)) == 0) {
        if (atomic_load(&ctl->shutdown)) return 0;
        kc_sleep_ms(2);
    }

    if (bounded) {
        uint64_t now = kc_now();
        atomic_store(&ctl->cur_gen, gen);
        atomic_store(&ctl->planner_gen, 0u);
        atomic_store(&ctl->plan_start_cyc, t0 + cps / 2u); atomic_store(&ctl->plan_start_gen, gen);   /* the injector binds a phase to the plan's own clock */
        pid = spawn_planner(gen, t0 + cps / 2u, 0);
        spawn_t = now;
        planner_gen = gen;
        atomic_store_explicit(&ctl->planner_gen, gen, memory_order_release);
        atomic_store_explicit(&ctl->planner_pid, (uint32_t)pid, memory_order_release);
    }

    for (;;) {
        uint64_t now = kc_now();

        if (atomic_load_explicit(&ctl->done, memory_order_acquire)) break;

        {   /* the controller process itself: if it is gone before it finished, say so, give logd time to copy the
             * ring out, and leave */
            uint32_t cp = atomic_load_explicit(&ctl->controller_pid, memory_order_acquire);
            if (cp && !ctl_dead && kill((pid_t)cp, 0) == -1 && errno == ESRCH &&
                !atomic_load_explicit(&ctl->done, memory_order_acquire)) {
                ctl_dead = 1;
                dead_at = now;
                if (!bounded) {              /* shared build: the planner shared its fate; nothing to restart */
                    now = kc_now();
                    kc_evm(&ring, EV_FAULT_OBS, now, FT_KILL, 0, 0);
                    kc_evm(&ring, EV_DETECT, kc_now(), 1, 0, 0);
                    fault_seen = 1;
                    fprintf(stderr, "supervisor: ALERT the controller process is gone (shared build: nothing to restart)\n");
                }
                atomic_store(&ctl->controller_dead, 1u);
            }
            if (ctl_dead && now > dead_at + 3 * cps) break;
        }
        handle_fault_request(bounded, &last_rq);
        if (!bounded) {
            /* shared build: watch the planner's heartbeat; there is nobody to restart */
            uint64_t hbs = atomic_load_explicit(&ctl->hb_stamp, memory_order_acquire);
            if (!fault_seen && !hung_seen && hbs && now > hbs + hb_miss) {
                kc_evm(&ring, EV_FAULT_OBS, hbs + hb_miss, FT_HANG, 0, 0);       /* onset: the missed deadline */
                kc_evm(&ring, EV_DETECT, kc_now(), 2, 0, 0);
                kc_evm(&ring, EV_ALERT, kc_now(), 1, 0, 0);
                fprintf(stderr, "supervisor: ALERT planner heartbeat lost (shared build: no restart)\n");
                hung_seen = 1;
            }
            kc_sleep_ms(2);
            continue;
        }

        /* ---- bounded build ---- */
        if (pid > 0) {
            int status;
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                uint64_t t_dead = kc_now();               /* stamped before anything else is done */
                int say_status = !atomic_load_explicit(&ctl->done, memory_order_relaxed);
                /* the planner is gone.  Seen first: a kill (FAULT_OBS kill).  After our own kill of a hung
                 * planner the fault was already observed and fenced as a hang (that path reaps it itself). */
                if (!hung_seen) {
                    uint64_t t_det = kc_now();
                    fence(&gen);                  /* FENCE FIRST (Q5 item 6): nothing below may delay it, and the alert text goes to stderr, which can block */
                    kc_evm(&ring, EV_FAULT_OBS, t_dead, FT_KILL, 0, 0);
                    kc_evm(&ring, EV_DETECT, t_det, 1, 0, 0);
                    kc_evm(&ring, EV_ALERT, kc_now(), planner_gen, 0, 0);
                    atomic_store(&ctl->hold_banner, 1u);
                }
                /* stderr can block: nothing is written to it before the fence, the death status included (Q6 item 6) */
                if (say_status) fprintf(stderr, "supervisor: planner pid %d ended, status 0x%x\n", (int)pid, (unsigned)status);
                if (!hung_seen) fprintf(stderr, "supervisor: ALERT planner lost; arm holding; generation %u\n", (unsigned)planner_gen);
                pid = 0; hung_seen = 0; t_kill = NEVER;
                if (cleanup_planner(planner_gen)) {
                    respawn_at = backoff(last_respawn, kc_now(), cps);
                } else {                          /* Q5 item 1: no verified cleanup, no respawn: stay stopped with the arm holding */
                    respawn_at = NEVER;
                    fprintf(stderr, "supervisor: ALERT cleanup of generation %u NOT verified: no respawn, the arm stays holding\n", (unsigned)planner_gen);
                }
            }
        }
        if (pid > 0 && !hung_seen) {
            uint64_t hbs = atomic_load_explicit(&ctl->hb_stamp, memory_order_acquire);
            uint32_t hbg = atomic_load_explicit(&ctl->hb_gen, memory_order_relaxed);
            uint64_t deadline = (hbg == gen && hbs >= spawn_t) ? hbs + hb_miss : spawn_t + hb_grace;
            if (now > deadline) {
                uint64_t t_det = kc_now();                                  /* the poll noticed it now */
                fence(&gen);                                                /* fence at detection, before any logging (Q5 item 6) */
                kc_evm(&ring, EV_FAULT_OBS, deadline, FT_HANG, 0, 0);       /* t_f: the first missed heartbeat (its deadline) */
                kc_evm(&ring, EV_DETECT, t_det, 2, 0, 0);
                kc_evm(&ring, EV_ALERT, kc_now(), planner_gen, 0, 0);
                atomic_store(&ctl->hold_banner, 1u);
                fprintf(stderr, "supervisor: ALERT planner heartbeat lost; arm holding; generation %u\n", (unsigned)planner_gen);
                hung_seen = 1;
                t_kill = deadline + t_hb;
            }
        }
        if (pid > 0 && hung_seen && now >= t_kill) {
            int status = 0, bad = 0;
            uint64_t end;
            if (kill(pid, SIGKILL) != 0) bad |= 1;
            kill_planner_uid();              /* its children first: same-priority FIFO children can starve a parent that has to take the signal */
            end = kc_now() + 2 * cps;
            for (;;) {
                pid_t w = waitpid(pid, &status, WNOHANG);
                if (w == pid) break;
                if (kc_now() > end) { bad |= 2; break; }
                kc_sleep_ms(1);
            }
            if (!cleanup_planner(planner_gen)) bad |= 4;                          /* Q5 item 1: survivors of the uid, or a scan that failed */
            kc_evm(&ring, EV_KILL, kc_now(), planner_gen, (uint32_t)bad, 0);     /* b: 0 = killed, reaped and the uid verified clean */
            if (bad) fprintf(stderr, "supervisor: ALERT kill of generation %u NOT verified (0x%x): no respawn, the arm stays holding\n", (unsigned)planner_gen, (unsigned)bad);
            pid = 0; hung_seen = 0; t_kill = NEVER;
            respawn_at = bad ? NEVER : backoff(last_respawn, kc_now(), cps);
        }
        if (pid == 0 && respawn_at != NEVER && kc_now() >= respawn_at) {
            uint64_t plan_start;
            respawn_at = NEVER;
            if (ceiling_probe(gen, cps) != 0) {                      /* recorded as CEILING b=0: the checker fails the trial; no planner */
                fprintf(stderr, "supervisor: ceiling probe failed for generation %u: no respawn\n", (unsigned)gen);
                continue;
            }
            if (!cleanup_planner(gen - 1)) {                         /* one more verified scan right before the spawn */
                fprintf(stderr, "supervisor: planner uid not clean before the respawn of generation %u: no respawn\n", (unsigned)gen);
                continue;
            }
            plan_start = kc_now() + cps / 20u;
            atomic_store(&ctl->plan_start_cyc, plan_start); atomic_store(&ctl->plan_start_gen, gen);
            kc_evm(&ring, EV_RESPAWN, kc_now(), gen, 0, 0);
            spawn_t = kc_now();
            pid = spawn_planner(gen, plan_start, 0);
            planner_gen = gen;
            last_respawn = spawn_t;
            atomic_store_explicit(&ctl->planner_gen, gen, memory_order_release);
            atomic_store_explicit(&ctl->planner_pid, (uint32_t)pid, memory_order_release);
            atomic_fetch_add(&ctl->respawns, 1u);
            atomic_store(&ctl->hold_banner, 0u);
        }
        kc_sleep_ms(2);
    }

    /* the run is over: stop the planner and everything of its uid, then leave; logd stops the door after copying the evidence */
    if (bounded) {
        if (pid > 0) {
            int status;
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
        }
        atomic_store_explicit(&ctl->planner_pid, 0u, memory_order_release);
        kill_planner_uid();
    }
    atomic_store(&ctl->shutdown, 1u);
    return 0;
}
