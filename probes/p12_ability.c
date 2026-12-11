/* Probe 12 (Q4 item 2): which ability-list tail keeps exec working AND leaves the planner with no privileged operation?
 * Usage: p12_ability VARIANT OUTFILE   (root; run on the guest, after tools/qnx/deploy.sh).  The child sets the priority
 * ceiling subrange with the chosen terminating entry, drops to uid 1001, execs `planner --t3 0,0` with stdout in OUTFILE;
 * the planner prints its isolation report (ceiling attempts three ways, privileged operations, limits).  Variants of the
 * entry that terminates the list:
 *   0 bare PROCMGR_AID_EOL     1 NONROOT|ALLOW|EOL     2 NONROOT|ALLOW|LOCK|EOL     3 NONROOT|DENY|LOCK|EOL
 *   4 NONROOT|DENY|EOL         5 ROOT|NONROOT|DENY|LOCK|EOL  */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/procmgr.h>
#include <sys/resource.h>
int main(int argc, char **argv)
{
    int v = argc > 1 ? atoi(argv[1]) : 0;
    const char *out = argc > 2 ? argv[2] : "/tmp/p12.txt";
    pid_t p = fork();
    if (p == 0) {
        unsigned tail[] = { PROCMGR_AID_EOL,
                            PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_EOL,
                            PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL,
                            PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL,
                            PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AID_EOL,
                            PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL };
        if (v == 20) {          /* variant 20: all six together */
            static const struct { int r; unsigned long long x; } la[] = { {RLIMIT_CORE,0},{RLIMIT_NOFILE,32},{RLIMIT_DATA,64u<<20},{RLIMIT_AS,256u<<20},{RLIMIT_NPROC,6},{RLIMIT_NTHR,16} };
            struct rlimit r2;
            unsigned k;
            for (k = 0; k < 6; k++) { r2.rlim_cur = r2.rlim_max = la[k].x; if (setrlimit(la[k].r, &r2)) _exit(123); }
            v = 0;
        }
        if (v >= 10) {          /* variants 10..15: bare EOL, plus ONE planner limit: CORE NOFILE DATA AS NPROC NTHR */
            static const struct { int r; unsigned long long x; } lm[] = { {RLIMIT_CORE,0},{RLIMIT_NOFILE,32},{RLIMIT_DATA,64u<<20},{RLIMIT_AS,256u<<20},{RLIMIT_NPROC,6},{RLIMIT_NTHR,16} };
            struct rlimit rl;
            rl.rlim_cur = rl.rlim_max = lm[v - 10].x;
            if (setrlimit(lm[v - 10].r, &rl)) _exit(123);
            v = 0;
        }
        int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        char *av[] = { "planner", "--t3", "0,0", NULL };
        if (fd != -1) { dup2(fd, 1); dup2(fd, 2); }
        if (procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK |
                               PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_PRIORITY, 0, 10, tail[v]) != 0) { printf("ability failed: %s\n", strerror(errno)); _exit(122); }
        setsid();
        if (setgid(1001) || setuid(1001)) _exit(120);
        execv("/data/kc/bin/planner", av);
        printf("exec failed: %s\n", strerror(errno));
        _exit(121);
    } else { int st; waitpid(p, &st, 0); printf("variant %d: child status %d\n", v, WIFEXITED(st) ? WEXITSTATUS(st) : -1); }
    return 0;
}
