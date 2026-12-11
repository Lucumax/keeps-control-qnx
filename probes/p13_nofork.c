/* Probe 13 (Q5 item 1): can the planner be denied process creation, and where may the denial be applied?
 * Usage: p13_nofork VARIANT      (root, on the guest).  Variants:
 *   0  deny FORK and SPAWN in the child BEFORE exec (with the priority subrange), then exec this program as `report`
 *   1  exec this program as `report` with only the priority subrange; `report` denies FORK and SPAWN itself (LOCK) first
 * `report` (uid 1001) tries fork, vfork-free posix_spawn, system(), a thread, and an attempt to take the denial back; it prints
 * what each did (printed to stdout; keep it under private/).  Also reads which timer-related rlimits can be set. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <signal.h>
#include <time.h>
#include <sys/wait.h>
#include <sys/procmgr.h>
#include <sys/resource.h>

#define DENY_FORK_SPAWN(extra) \
    procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_FORK, \
                       PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_SPAWN, \
                       PROCMGR_AID_EOL)

static void *th(void *a) { (void)a; return NULL; }

static void report(const char *self, int deny_here)
{
    pid_t c;
    pthread_t t;
    pid_t sp = 0;
    char *av[] = { "true", NULL };
    int r, st;
    struct rlimit rl;
    printf("report uid %d\n", (int)getuid());
    if (deny_here) {
        errno = 0;
        r = DENY_FORK_SPAWN(0);
        printf("deny FORK+SPAWN in report: %d errno %d (%s)\n", r, errno, strerror(errno));
    }
    errno = 0; c = fork();
    if (c == 0) _exit(0);
    printf("fork: %s errno %d (%s)\n", c < 0 ? "refused" : "ALLOWED", c < 0 ? errno : 0, c < 0 ? strerror(errno) : "");
    if (c > 0) waitpid(c, &st, 0);
    errno = 0; r = posix_spawn(&sp, "/bin/true", NULL, NULL, av, NULL);
    printf("posix_spawn: %s rc %d\n", r ? "refused" : "ALLOWED", r);
    if (!r) waitpid(sp, &st, 0);
    errno = 0; r = system("true");
    printf("system: rc %d errno %d\n", r, errno);
    errno = 0; c = spawnl(P_NOWAIT, "/bin/true", "true", NULL);
    printf("spawnl: %s errno %d (%s)\n", c < 0 ? "refused" : "ALLOWED", c < 0 ? errno : 0, c < 0 ? strerror(errno) : "");
    if (c > 0) waitpid(c, &st, 0);
    r = pthread_create(&t, NULL, th, NULL);
    printf("pthread_create: %s\n", r ? "refused" : "allowed");
    if (!r) pthread_join(t, NULL);
    errno = 0;
    r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_FORK, PROCMGR_AID_EOL);
    printf("take the denial back (ALLOW FORK): rc %d errno %d (%s)\n", r, errno, strerror(errno));
    errno = 0; c = fork();
    if (c == 0) _exit(0);
    printf("fork after trying to take it back: %s\n", c < 0 ? "refused" : "ALLOWED");
    if (c > 0) waitpid(c, &st, 0);
    {   /* timers: how many can be created, with and without a limit */
        static const struct { int res; const char *n; } L[] = { { RLIMIT_TIMERS_NP, "TIMERS_NP" }, { RLIMIT_SIGEVENT_NP, "SIGEVENT_NP" }, { RLIMIT_CHANNELS_NP, "CHANNELS_NP" } };
        unsigned i;
        for (i = 0; i < sizeof L / sizeof L[0]; i++) {
            if (getrlimit(L[i].res, &rl) == 0) printf("rlimit %s cur %llu max %llu\n", L[i].n, (unsigned long long)rl.rlim_cur, (unsigned long long)rl.rlim_max);
            else printf("rlimit %s get failed: %s\n", L[i].n, strerror(errno));
        }
    }
}

int main(int argc, char **argv)
{
    int v = argc > 1 ? atoi(argv[1]) : 0;
    if (argc > 3 && !strcmp(argv[1], "limit")) {           /* one setting per process: p13_nofork limit RES VALUE [sig] then count timers */
        struct rlimit rl2; timer_t tm; struct sigevent ev; int n = 0, rr;
        rl2.rlim_cur = rl2.rlim_max = (rlim_t)atoi(argv[3]);
        errno = 0; rr = setrlimit(atoi(argv[2]), &rl2);
        printf("setrlimit(%s, %s): rc %d errno %d (%s)\n", argv[2], argv[3], rr, errno, strerror(errno));
        memset(&ev, 0, sizeof ev); ev.sigev_notify = argc > 4 ? SIGEV_SIGNAL : SIGEV_NONE; ev.sigev_signo = SIGUSR1;
        while (n < 2000 && timer_create(CLOCK_MONOTONIC, &ev, &tm) == 0) n++;
        printf("timers created before refusal (cap 2000): %d, errno %d (%s)\n", n, n < 2000 ? errno : 0, n < 2000 ? strerror(errno) : "-");
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "report")) { report(argv[0], argc > 2 && !strcmp(argv[2], "deny")); return 0; }
    {
        pid_t p = fork();
        if (p == 0) {
            char *av[] = { "p13_nofork", "report", v != 0 ? "deny" : "nodeny", NULL };
            int fd = open("/tmp/p13_out.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
            if (fd != -1) { dup2(fd, 1); dup2(fd, 2); }
            setvbuf(stdout, NULL, _IOLBF, 0);
            if (v == 0) {
                errno = 0;
                if (DENY_FORK_SPAWN(0) != 0) { printf("deny before exec failed: %s\n", strerror(errno)); _exit(122); }
            } else if (v == 2) {      /* FORK only before exec; SPAWN is denied by the report */
                errno = 0;
                if (procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_FORK, PROCMGR_AID_EOL) != 0) { printf("deny FORK before exec failed: %s\n", strerror(errno)); _exit(122); }
            }
            if (procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK |
                                   PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_PRIORITY, 0, 10, PROCMGR_AID_EOL) != 0) { printf("ability failed: %s\n", strerror(errno)); _exit(122); }
            setsid();
            if (setgid(1001) || setuid(1001)) _exit(120);
            execv("/data/kc/bin/p13_nofork", av);
            printf("exec failed: %s\n", strerror(errno));
            _exit(121);
        } else { int st; waitpid(p, &st, 0); printf("variant %d: child status %d\n", v, WIFEXITED(st) ? WEXITSTATUS(st) : -1); }
    }
    return 0;
}
