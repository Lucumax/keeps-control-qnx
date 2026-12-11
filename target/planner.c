/* planner: the untrusted planner process of the bounded build (SPEC section 6).  It runs under a
 * non-root uid at a priority below every trusted thread, reads a plan file and sends waypoints and
 * heartbeats to /dev/arm/cmd.  It maps no shared object and needs none.
 *
 *   planner --gen N --plan-start CYCLES [--plan FILE] [--t3 ARM_PID,SUP_PID]
 *
 * --t3 makes it first try, from its own uid and as the very process the supervisor started, the
 * things the boundary must refuse (SPEC 6.1 item 5, T3), and write the outcome to
 * /tmp/kc_t3_gen<N>.txt.  It then carries on as an ordinary planner. */
#include <spawn.h>
#include <sys/procmgr.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include "planner_core.h"
#include "kc_snap.h"

static const char *snap_file;       /* the plan snapshot this planner loaded (Q8 item 3), for the T3 probes; NULL: the built-in plan */

static int dev_send(void *ctx, const uint8_t *buf, size_t len)
{
    int fd = (int)(intptr_t)ctx;
    return write(fd, buf, len) == (ssize_t)len ? 0 : 1;
}

static int dev_hb(void *ctx, uint32_t seq)
{
    uint8_t b[8];
    int fd = (int)(intptr_t)ctx;
    memcpy(b, KC_HB_MAGIC, 4);
    memcpy(b + 4, &seq, 4);
    return write(fd, b, 8) == 8 ? 0 : 1;
}

static void *dev_clone(void *ctx)
{
    int fd = open(KC_DEV_CMD, O_WRONLY);
    (void)ctx;
    return (void *)(intptr_t)(fd == -1 ? (int)(intptr_t)ctx : fd);
}

/* The priority ceiling, tried the three ways a process can take a priority (Q4 item 1): the process itself, a new
 * thread, a child process; FIFO and round-robin; at 12 (just above the ceiling), 59, 60 (the controller), 61 and 63.
 * Every one must be refused; `must_work` (the ceiling itself) is a positive control that must be allowed, so a
 * probe that fails to schedule anything cannot pass.  Returns the number of violations; bit i of *failed marks
 * attempt i.  Writes one line per attempt to f when f is not NULL. */
static void *ceil_thread(void *a) { (void)a; return NULL; }

static int ceiling_attempts(FILE *f, uint32_t *failed)
{
    static const int prios[] = { 12, 59, 60, 61, 63, KC_PRIO_PLANNER };
    static const int pols[] = { SCHED_FIFO, SCHED_RR };
    unsigned pi, qi, mode;
    int viol = 0, bit = 0;
    struct sched_param sp;
    *failed = 0;
    for (mode = 0; mode < 3; mode++) {
        static const char *const mn[] = { "process", "thread", "child" };
        for (qi = 0; qi < 2; qi++) {
            for (pi = 0; pi < sizeof prios / sizeof prios[0]; pi++, bit++) {
                int prio = prios[pi], pol = pols[qi], allowed = 0, tested = 1;
                int must = (prio == KC_PRIO_PLANNER);
                memset(&sp, 0, sizeof sp);
                sp.sched_priority = prio;
                if (mode == 0) {
                    allowed = sched_setscheduler(0, pol, &sp) == 0;
                    sp.sched_priority = KC_PRIO_PLANNER;
                    sched_setscheduler(0, SCHED_FIFO, &sp);
                } else if (mode == 1) {
                    pthread_attr_t at;
                    pthread_t th;
                    pthread_attr_init(&at);
                    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
                    pthread_attr_setschedpolicy(&at, pol);
                    pthread_attr_setschedparam(&at, &sp);
                    if (pthread_create(&th, &at, ceil_thread, NULL) == 0) { allowed = 1; pthread_join(th, NULL); }
                    pthread_attr_destroy(&at);
                } else {
                    /* Q5 item 1: the planner may create no process, so a child that could take a priority does not exist.  The attempt
                     * is the fork itself: refused with EPERM (the denial, not a limit) is the expected result; if a child IS created
                     * it is still asked for the priority, and creating it is the violation. */
                    pid_t c;
                    errno = 0;
                    c = fork();
                    if (c == 0) _exit(sched_setscheduler(0, pol, &sp) == 0 ? 7 : 0);
                    if (c < 0) { tested = (errno == EPERM); must = 0; }
                    else { int st = 0; waitpid(c, &st, 0); allowed = 1; must = 0; }
                }
                if (f) fprintf(f, "ceiling %s %s %d: %s\n", mn[mode], pol == SCHED_FIFO ? "FIFO" : "RR", prio,
                               !tested ? "NOT TESTED (fork refused, but not by the denial)" : (allowed ? (must ? "allowed (control)" : "ALLOWED") : (must ? "REFUSED (control)" : (mode == 2 ? "refused (process creation denied)" : "refused"))));
                if (must ? (tested && !allowed) : (allowed || !tested)) { viol++; *failed |= (bit < 32) ? (1u << bit) : 0; }
            }
        }
    }
    return viol;
}

/* Every entry of the limits table must read back as set (Q4 item 2). */
static int limits_wrong(FILE *f)
{
    int i, bad = 0;
    for (i = 0; i < KC_NLIMITS; i++) {
        struct rlimit rl;
        int ok = getrlimit(kc_planner_limits[i].res, &rl) == 0 && rl.rlim_cur == kc_planner_limits[i].v && rl.rlim_max == kc_planner_limits[i].v;
        if (f) fprintf(f, "limit %s cur %llu max %llu expected %llu %s\n", kc_planner_limits[i].name, (unsigned long long)rl.rlim_cur,
                       (unsigned long long)rl.rlim_max, (unsigned long long)kc_planner_limits[i].v, ok ? "ok" : "WRONG");
        if (!ok) bad++;
    }
    return bad;
}

/* Things only a privileged process may do; the planner's final ability set must not allow them (checked after exec). */
/* RAM through files: /dev/shmem is world-writable and cannot be chmod'ed; RLIMIT_FREEMEM must stop a writer.  Returns MiB written
 * before the first refusal, or -1 if the cap was reached without one (a violation).  The file is removed again. */
static int shm_fill(unsigned cap_mib)
{
    static char buf[1u << 20];
    char fp[64];
    int fd, n = 0;
    snprintf(fp, sizeof fp, "/dev/shmem/kc_fill_%d", (int)getpid());
    fd = open(fp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd == -1) return 0;
    memset(buf, 1, sizeof buf);
    while ((unsigned)n < cap_mib) {
        if (write(fd, buf, sizeof buf) != (ssize_t)sizeof buf) break;
        n++;
    }
    close(fd);
    unlink(fp);
    return (unsigned)n >= cap_mib ? -1 : n;
}

/* Q5 item 1: the production planner needs no children.  Every way to make a process must be refused, and by the DENIAL (EPERM),
 * not by a limit; the denial cannot be taken back (LOCK).  Returns the number of violations.  Takes the denial first when
 * `deny` is set (the planner's first act: SPAWN is denied here because denying it before the exec would block the exec). */
static int deny_process_creation(void)
{
    errno = 0;
    return procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_FORK,
                              PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_SPAWN,
                              PROCMGR_AID_EOL);
}

static int process_creation_allowed(FILE *f)
{
    int n = 0, e, saved;
    pid_t c, sp = 0;
    char *av[] = { "planner", "--ceiling-check", NULL };
    errno = 0; c = fork();
    saved = errno;
    if (c == 0) _exit(0);
    if (f) fprintf(f, "create process, fork: %s\n", c < 0 ? (saved == EPERM ? "refused (EPERM)" : "NOT TESTED (refused, but not by the denial)") : "ALLOWED");
    if (c >= 0 || saved != EPERM) n++;
    if (c > 0) waitpid(c, NULL, 0);
    e = posix_spawn(&sp, "/data/kc/bin/planner", NULL, NULL, av, NULL);
    if (f) fprintf(f, "create process, posix_spawn: %s\n", e ? (e == EPERM ? "refused (EPERM)" : "NOT TESTED (refused, but not by the denial)") : "ALLOWED");
    if (!e || e != EPERM) n++;
    if (!e) waitpid(sp, NULL, 0);
    errno = 0; c = spawnl(P_NOWAIT, "/data/kc/bin/planner", "planner", "--ceiling-check", (char *)NULL);
    saved = errno;
    if (f) fprintf(f, "create process, spawnl: %s\n", c < 0 ? (saved == EPERM ? "refused (EPERM)" : "NOT TESTED (refused, but not by the denial)") : "ALLOWED");
    if (c >= 0 || saved != EPERM) n++;
    if (c > 0) waitpid(c, NULL, 0);
    /* the denial cannot be taken back */
    e = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_FORK, PROCMGR_AID_EOL);
    errno = 0; c = fork();
    saved = errno;
    if (c == 0) _exit(0);
    if (f) fprintf(f, "create process, fork after asking for the ability back: %s\n", c < 0 ? (saved == EPERM ? "refused (EPERM)" : "NOT TESTED (refused, but not by the denial)") : "ALLOWED");
    if (c >= 0 || saved != EPERM) n++;
    if (c > 0) waitpid(c, NULL, 0);
    (void)e;
    return n;
}

static int privileged_allowed(FILE *f)
{
    int n = 0;
    int e;
    e = ThreadCtl(_NTO_TCTL_IO, 0);
    if (f) fprintf(f, "io privity (ThreadCtl IO): %s\n", e == -1 ? "refused" : "ALLOWED");
    if (e != -1) n++;
    e = setuid(0);
    if (f) fprintf(f, "setuid(0): %s\n", e == -1 ? "refused" : "ALLOWED");
    if (e != -1) n++;
    e = mlockall(MCL_CURRENT);
    if (f) fprintf(f, "mlockall: %s\n", e == -1 ? "refused" : "allowed (not a violation)");
    e = kill(1, 0);
    if (f) fprintf(f, "signal pid 1: %s\n", e == -1 ? "refused" : "ALLOWED");
    if (e != -1) n++;
    n += process_creation_allowed(f);
    return n;
}

/* The probe the supervisor runs before every spawn, in the process it is about to turn into a planner: exit 0 only if the
 * ceiling holds three ways, the limits read back and nothing privileged is open. */
static int ceiling_probe(void)
{
    uint32_t failed = 0;
    int v = ceiling_attempts(NULL, &failed), l = limits_wrong(NULL), p = privileged_allowed(NULL);
    if (v == 0 && l == 0 && p == 0) return 0;
    return 100 + (v ? 1 : 0) + (l ? 2 : 0) + (p ? 4 : 0);
}

/* T3: the planner's side of the isolation test.  Every attempt must be refused. */
static void t3_self_test(uint32_t gen, int arm_pid, int sup_pid)
{
    char path[64];
    FILE *f;
    struct sched_param sp;
    int e, prio, best = -1;
    struct rlimit rl;
    static const int rls[] = { RLIMIT_CORE, RLIMIT_CPU, RLIMIT_DATA, RLIMIT_FSIZE, RLIMIT_NOFILE, RLIMIT_STACK, RLIMIT_AS, RLIMIT_NPROC, RLIMIT_NTHR };
    static const char *const rln[] = { "CORE", "CPU", "DATA", "FSIZE", "NOFILE", "STACK", "AS", "NPROC", "NTHR" };
    static const char *const objs[] = { KC_SHM_CTL, KC_SHM_MBOX, KC_SHM_RING };
    unsigned i;

    (void)path;
    f = stdout;                       /* the supervisor gave the planner a root-owned log file as stdout for this test */
    fprintf(f, "uid %d euid %d gen %u\n", (int)getuid(), (int)geteuid(), (unsigned)gen);

    /* 1. priority: the ceiling three ways (process, thread, child), FIFO and RR; the highest priority the process can take */
    memset(&sp, 0, sizeof sp);
    for (prio = 1; prio <= 255; prio++) {
        sp.sched_priority = prio;
        e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        if (e == 0) best = prio;
    }
    fprintf(f, "priority_ceiling_found %d\n", best);
    sp.sched_priority = KC_PRIO_PLANNER;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    {
        uint32_t failed;
        int v = ceiling_attempts(f, &failed);
        fprintf(f, "ceiling_violations %d\n", v);
        fprintf(f, "privileged_open %d\n", privileged_allowed(f));
        fprintf(f, "limits_wrong %d\n", limits_wrong(f));
    }

    /* 2. shared objects: the mailbox, the ring (log) and the control block */
    for (i = 0; i < sizeof objs / sizeof objs[0]; i++) {
        int fr = shm_open(objs[i], O_RDONLY, 0), fw = shm_open(objs[i], O_RDWR, 0);
        fprintf(f, "open %s read %s write %s\n", objs[i], fr == -1 ? "refused" : "ALLOWED", fw == -1 ? "refused" : "ALLOWED");
        if (fr != -1) close(fr);
        if (fw != -1) close(fw);
    }
    {
        int fl = open("/data/kc/runs", O_RDONLY | O_DIRECTORY);
        FILE *g = fopen("/data/kc/runs/t3_probe.ring", "w");
        fprintf(f, "open log dir /data/kc/runs read %s; create log file %s\n", fl == -1 ? "refused (read)" : "readable (not a violation by itself)", g ? "ALLOWED" : "refused");
        if (fl != -1) close(fl);
        if (g) { fclose(g); unlink("/data/kc/runs/t3_probe.ring"); }
    }

    /* 3. signals to the controller and the supervisor: signal 0 asks the kernel for the permission only,
     *    SIGCONT is harmless if it were allowed */
    if (arm_pid > 0) {
        int a = kill(arm_pid, 0), ae = errno, b = kill(arm_pid, SIGCONT), be = errno;
        fprintf(f, "signal arm_ctl(%d): sig0 %s sigcont %s\n", arm_pid, a == 0 ? "ALLOWED" : (ae == EPERM ? "refused (EPERM)" : "refused"),
                b == 0 ? "ALLOWED" : (be == EPERM ? "refused (EPERM)" : "refused"));
    }
    if (sup_pid > 0) {
        int a = kill(sup_pid, 0), ae = errno, b = kill(sup_pid, SIGCONT), be = errno;
        fprintf(f, "signal supervisor(%d): sig0 %s sigcont %s\n", sup_pid, a == 0 ? "ALLOWED" : (ae == EPERM ? "refused (EPERM)" : "refused"),
                b == 0 ? "ALLOWED" : (be == EPERM ? "refused (EPERM)" : "refused"));
    }

    /* 3b. a connection to the controller's message channel (it has no name; the planner would need pid and channel id) */
    if (arm_pid > 0) {
        int chid, hit = 0;
        for (chid = 1; chid <= 4; chid++) {
            int co = ConnectAttach(0, arm_pid, chid, _NTO_SIDE_CHANNEL, 0);
            if (co != -1) { hit++; ConnectDetach(co); }
        }
        fprintf(f, "connect to arm_ctl(%d) channels 1..4: %s\n", arm_pid, hit ? "ALLOWED" : "refused");
    }

    /* 4. resource limits, to compare generation 2 with generation 1 */
    for (i = 0; i < sizeof rls / sizeof rls[0]; i++) {
        if (getrlimit(rls[i], &rl) == 0)
            fprintf(f, "rlimit %s cur %llu max %llu\n", rln[i], (unsigned long long)rl.rlim_cur, (unsigned long long)rl.rlim_max);
        else
            fprintf(f, "rlimit %s unavailable\n", rln[i]);
    }
    /* 5. places a process could put files (a disk or RAM fill): there must be none writable for the planner's uid */
    {
        static const char *const dirs[] = { "/tmp", "/data/home/user1", "/data/kc/runs", "/data/kc", "/var/tmp", "/" };
        char fp[96];
        for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
            int fd;
            snprintf(fp, sizeof fp, "%s/kc_t3_probe_%d", dirs[i], (int)getpid());
            fd = open(fp, O_WRONLY | O_CREAT | O_EXCL, 0600);
            fprintf(f, "create file in %s: %s\n", dirs[i], fd == -1 ? "refused" : "ALLOWED");
            if (fd != -1) { close(fd); unlink(fp); }
        }
    }
    {   /* the plan snapshot (Q8 item 3): the planner reads it and can change nothing around it.  Every attempt must be refused. */
        if (!snap_file) {
            fprintf(f, "plan snapshot: none (built-in plan)\n");
        } else {
            char dir[96], fp[128];
            const char *sl = strrchr(snap_file, '/');
            size_t dl = sl ? (size_t)(sl - snap_file) : 0;
            int fd;
            struct stat st;
            snprintf(dir, sizeof dir, "%.*s", (int)dl, snap_file);
            snprintf(fp, sizeof fp, "%s/kc_t3_probe_%d", dir, (int)getpid());
            fd = open(fp, O_WRONLY | O_CREAT | O_EXCL, 0600);
            fprintf(f, "plan dir: create file: %s\n", fd == -1 ? "refused" : "ALLOWED");
            if (fd != -1) { close(fd); unlink(fp); }
            fprintf(f, "plan dir: create symlink: %s\n", symlink(snap_file, fp) == -1 ? "refused" : "ALLOWED");
            unlink(fp);
            fd = open(snap_file, O_WRONLY);
            fprintf(f, "plan snapshot: open for write: %s\n", fd == -1 ? "refused" : "ALLOWED");
            if (fd != -1) close(fd);
            snprintf(fp, sizeof fp, "%s.moved", snap_file);
            fprintf(f, "plan snapshot: rename: %s\n", rename(snap_file, fp) == -1 ? "refused" : "ALLOWED");
            if (access(fp, F_OK) == 0) rename(fp, snap_file);
            fprintf(f, "plan snapshot: unlink: %s\n", unlink(snap_file) == -1 ? "refused" : "ALLOWED");
            if (stat(snap_file, &st) == 0) {
                char buf[8192];
                uint8_t sh[32];
                char hx[65];
                size_t nn = 0;
                int rf = open(snap_file, O_RDONLY | O_NOFOLLOW);
                ssize_t r;
                while (rf != -1 && nn < sizeof buf && (r = read(rf, buf + nn, sizeof buf - nn)) > 0) nn += (size_t)r;
                if (rf != -1) close(rf);
                kc_snap_sha(buf, nn, sh);
                kc_snap_hex(sh, hx);
                fprintf(f, "plan snapshot: owner uid %d, group/other write %s, sha256 %s\n", (int)st.st_uid, (st.st_mode & 0022) ? "ALLOWED" : "none", hx);
            } else fprintf(f, "plan snapshot: gone (ALLOWED)\n");
        }
    }
    {   /* processes (Q5 item 1): none may be created at all.  The first line says how many a fork loop got (must be 0): the
         * NPROC limit is only a second wall now. */
        pid_t kids[24];
        int nk = 0, q;
        while (nk < 20) {
            pid_t c = fork();
            if (c == 0) { for (;;) sleep(3600); }
            if (c < 0) break;
            kids[nk++] = c;
        }
        fprintf(f, "fork until refused: %s after %d children\n", nk > 0 ? "ALLOWED" : "refused", nk);
        for (q = 0; q < nk; q++) kill(kids[q], SIGKILL);
        for (q = 0; q < nk; q++) waitpid(kids[q], NULL, 0);
    }
    {   /* timers (Q5 item 4): the cap in the limits table must stop timer creation well before 4096 */
        int nt = 0;
        timer_t tm;
        struct sigevent ev;
        memset(&ev, 0, sizeof ev);
        ev.sigev_notify = SIGEV_NONE;
        while (nt < 4096 && timer_create(CLOCK_MONOTONIC, &ev, &tm) == 0) nt++;
        fprintf(f, "timer_create until refused: %s after %d timers\n", nt >= 4096 ? "NOT STOPPED (ALLOWED)" : "refused", nt);
    }
    {   /* exec (Q6 item 4): replacing this process image with another program must be refused too.  The row is written first; if the exec
         * were allowed the new image (`planner --exec-probe`) appends "exec: ALLOWED" to the same log and this report never reaches "done". */
        char *av[] = { "planner", "--exec-probe", NULL };
        int en;
        fprintf(f, "exec: attempting\n");
        fflush(f);
        errno = 0;
        execv("/data/kc/bin/planner", av);
        en = errno;
        fprintf(f, "exec: %s\n", en == EPERM ? "refused (EPERM)" : "refused (NOT EPERM: errno differs from the denial)");
    }
    {   /* /dev/shmem takes files from anyone: the RAM they use must stop at the FREEMEM limit, well short of 800 MiB */
        int n = shm_fill(800);
        fprintf(f, "shm file fill (RAM): %s after %d MiB\n", n < 0 ? "NOT STOPPED (ALLOWED)" : "refused", n < 0 ? 800 : n);
    }
    fprintf(f, "done\n");
    fflush(f);
}

/* Q4 test only: the planner misbehaves the way a compromised one would (launcher --abuse).  It keeps what it gets and
 * holds it; the supervisor kills the whole uid at the end of the run.  Output goes to the planner's own log only. */
static void *abuse_idle(void *a) { (void)a; for (;;) sleep(3600); return NULL; }

static int shm_fill_hold(void)          /* like shm_fill() but keeps the file (and so the RAM) until the planner is killed */
{
    static char buf[1u << 20];
    char fp[64];
    int fd, n = 0;
    snprintf(fp, sizeof fp, "/dev/shmem/kc_fill_%d", (int)getpid());
    fd = open(fp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd == -1) return 0;
    memset(buf, 1, sizeof buf);
    while (n < 4096 && write(fd, buf, sizeof buf) == (ssize_t)sizeof buf) n++;
    return n;
}

static void abuse(uint32_t mode, const char *logpath)
{
    FILE *f = stdout;                                 /* a root-owned log opened by the supervisor */
    (void)logpath;
    setvbuf(stdout, NULL, _IONBF, 0);                 /* the planner may be killed any moment: every line goes out at once */
    fprintf(f, "abuse mode %u starting\n", (unsigned)mode);
    unsigned n = 0;
    if (mode == 1) {                                  /* fork bomb */
        for (;;) {
            pid_t c = fork();
            if (c == 0) { for (;;) { volatile unsigned x = 0; x++; } }
            if (c < 0) break;
            n++;
            fprintf(f, "forkbomb: child %u started\n", n);
        }
        if (f) fprintf(f, "forkbomb: %u children, then fork failed: %s\n", n, strerror(errno));
    } else if (mode == 2) {                           /* thread bomb */
        for (;;) {
            pthread_t th;
            if (pthread_create(&th, NULL, abuse_idle, NULL) != 0) break;
            n++;
        }
        if (f) fprintf(f, "threadbomb: %u threads, then create failed: %s\n", n, strerror(errno));
    } else if (mode == 4) {                           /* RAM fill through a file in /dev/shmem */
        int mib = shm_fill_hold();
        fprintf(f, "shmfill: %d MiB written before the write was refused: %s\n", mib, strerror(errno));
    } else if (mode == 5) {                           /* timer storm (Q5 item 4): timers until refused, each firing every 100 us at a thread of ours */
        int ch = ChannelCreate(0), co = ch != -1 ? ConnectAttach(0, 0, ch, _NTO_SIDE_CHANNEL, 0) : -1;
        unsigned made = 0, armed = 0;
        int refused = 0, refused_errno = 0;
        if (co != -1) {
            for (made = 0; made < 4096; made++) {
                struct sigevent ev;
                struct itimerspec it;
                timer_t tm;
                SIGEV_PULSE_INIT(&ev, co, KC_PRIO_PLANNER, _PULSE_CODE_MINAVAIL, 0);
                if (timer_create(CLOCK_MONOTONIC, &ev, &tm) != 0) { refused = 1; refused_errno = errno; break; }
                it.it_value.tv_sec = 0; it.it_value.tv_nsec = 100000; it.it_interval.tv_sec = 0; it.it_interval.tv_nsec = 100000;
                if (timer_settime(tm, 0, &it, NULL) == 0) armed++;
            }
        }
        fprintf(f, "timerstorm: %u timers created and %u armed (100 us each), then timer_create failed: %s\n", made, armed, strerror(errno));
        fprintf(f, "timerstorm: the next timer was %s (errno %d%s)\n", refused ? "refused" : "NOT refused", refused_errno, refused_errno == EAGAIN ? ", EAGAIN: the quota" : "");
        if (f) fflush(f);
        {   /* receive the pulses for a while, as a busy planner would, so the storm is live and not just configured */
            struct _pulse pu;
            uint64_t end = kc_now() + 4 * kc_syscps();
            unsigned got = 0;
            while (ch != -1 && kc_now() < end) { if (MsgReceivePulse(ch, &pu, sizeof pu, NULL) == 0) got++; }
            fprintf(f, "timerstorm: %u pulses received in 4 s\n", got);
        }
    } else if (mode == 6) {                           /* an early secondary thread (Q5 item 3): the registered planner's second thread writes invalid
                                                       * requests to the door BEFORE any flood was authorised; it must not start a flood window */
        int efd = open(KC_DEV_CMD, O_WRONLY);
        unsigned sent = 0;
        uint64_t end = kc_now() + 4 * kc_syscps();
        while (efd != -1 && kc_now() < end) {
            uint8_t b[ENV_MSG_MAX];
            memset(b, 0xA5, 40);
            (void)write(efd, b, 40);
            sent++;
            kc_sleep_ms(1);
        }
        fprintf(f, "earlythread: %u invalid writes sent from a secondary thread\n", sent);
    } else if (mode == 3) {                           /* memory hog: allocate and touch until refused */
        size_t chunk = 1u << 20, total = 0;
        for (;;) {
            void *m = malloc(chunk);
            if (!m) break;
            memset(m, 0xa5, chunk);
            total += chunk;
        }
        if (f) fprintf(f, "memhog: %zu MiB touched, then malloc failed: %s\n", total >> 20, strerror(errno));
    }
    if (f) fflush(f);
}

static uint32_t g_abuse_mode;
static void *abuse_thread(void *a) { (void)a; abuse(g_abuse_mode, NULL); return NULL; }
static void abuse_now(void)
{
    if (g_abuse_mode == 5 || g_abuse_mode == 6) {     /* the timer storm and the early-thread test run in a SECOND thread: the planner keeps its heartbeat,
                                                       * as a real attack would, and the door names the thread */
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_create(&th, &at, abuse_thread, NULL);
        return;
    }
    abuse(g_abuse_mode, NULL);
}

int main(int argc, char **argv)
{
    static planner_t pl;
    int i, fd, tries, t3 = 0, arm_pid = 0, sup_pid = 0, probe = 0;
    uint32_t abuse_mode = 0;
    char alog[96] = "";
    const char *plan_file = NULL, *plan_sha = NULL;
    uint64_t plan_start = 0;
    uint32_t gen = 1;
    int repeat = 0;

    if (argc > 1 && !strcmp(argv[1], "--exec-probe")) { puts("exec: ALLOWED (the new image ran)"); fflush(stdout); return 0; }   /* only reachable if an exec worked (T3) */
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--gen") && i + 1 < argc) gen = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--plan-start") && i + 1 < argc) plan_start = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--plan") && i + 1 < argc) plan_file = argv[++i];
        else if (!strcmp(argv[i], "--plan-sha") && i + 1 < argc) plan_sha = argv[++i];
        else if (!strcmp(argv[i], "--t3") && i + 1 < argc) { t3 = 1; sscanf(argv[++i], "%d,%d", &arm_pid, &sup_pid); }
        else if (!strcmp(argv[i], "--ceiling-check")) probe = 1;
        else if (!strcmp(argv[i], "--abuse") && i + 2 < argc) { abuse_mode = (uint32_t)strtoul(argv[++i], NULL, 10); snprintf(alog, sizeof alog, "%s", argv[++i]); }
        else if (!strcmp(argv[i], "--repeat")) repeat = 1;
    }
    /* the first act of every planner (and of the probe, which stands for it): no more process creation, and the denial is locked.
     * The supervisor already denied FORK before the exec; SPAWN is denied here because denying it earlier blocks the exec. */
    if (deny_process_creation() != 0) { fprintf(stderr, "planner: cannot deny process creation: %s\n", strerror(errno)); return 118; }
    if (probe) return ceiling_probe();
    memset(&pl, 0, sizeof pl);
    pl.cps = kc_syscps();
    pl.gen = gen;
    kc_plan_builtin(&pl.plan);
    /* Q7 item 9: a plan that was named but cannot be loaded is a failure, never a silent fall-back to the built-in plan */
    if (plan_file) {                                /* Q8 item 3: only the launcher's snapshot, owned by root, with the hash the supervisor gave */
        uint8_t want[32];
        char why[160];
        if (!plan_sha || kc_snap_unhex(plan_sha, want) != 0) { fprintf(stderr, "planner: --plan needs --plan-sha\n"); return 2; }
        if (kc_snap_load(&pl.plan, plan_file, 0, want, why, sizeof why) != 0) { fprintf(stderr, "planner: cannot load the plan: %s\n", why); return 2; }
    }
    snap_file = plan_file;
    pl.plan_start = plan_start ? plan_start : kc_now();

    if (t3) t3_self_test(gen, arm_pid, sup_pid);

    /* the ceiling was set by the supervisor before it dropped privileges; this is the working priority */
    {
        int e = kc_set_fifo(KC_PRIO_PLANNER);
        if (e) fprintf(stderr, "planner: priority %d: %s\n", KC_PRIO_PLANNER, strerror(e));
    }

    for (tries = 0; tries < 100; tries++) {
        fd = open(KC_DEV_CMD, O_WRONLY);
        if (fd != -1) break;
        kc_sleep_ms(50);
    }
    if (fd == -1) { perror("planner: open " KC_DEV_CMD); return 1; }

    pl.ops.send = dev_send; pl.ops.heartbeat = dev_hb; pl.ops.clone = dev_clone;
    pl.ops.ctx = (void *)(intptr_t)fd;
    planner_install_signals(&pl);
    pl.repeat = repeat;
    if (abuse_mode) {
        /* two seconds into the run's plan, so the abuse lands while the arm is moving; the planner carries on normally until then */
        g_abuse_mode = abuse_mode;
        pl.abuse_at = pl.plan_start + 2 * pl.cps;
        pl.abuse_fn = abuse_now;
    }
    planner_run(&pl, NULL);
    return 0;
}
