/* Probe 3 (planner isolation), part 1: can a process started as root be given a priority ceiling that
 * survives setuid() to a non-root uid?  Usage: p3_ceiling VARIANT.  Prints the highest SCHED_FIFO priority the
 * process can take afterwards, and what procmgr_ability() returned. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/procmgr.h>
static int highest(void) {
    int best = -1; struct sched_param sp; memset(&sp, 0, sizeof sp);
    for (int p = 1; p <= 255; p++) { sp.sched_priority = p; if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0) best = p; }
    return best;
}
int main(int argc, char **argv) {
    int v = argc > 1 ? atoi(argv[1]) : 0, r = 0;
    if (argc > 2) { printf("exec ok: uid %d, highest priority %d\n", (int)getuid(), highest()); return 0; }
    errno = 0;
    switch (v) {
    case 0: break;
    case 1: r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    case 2: r = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    case 3: r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_ROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    case 5: r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    case 6: r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_SPAWN,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    case 7: r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    case 8: r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_PRIORITY, 0, 10,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_SPAWN,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    case 4: r = procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_PRIORITY,
                                   PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL); break;
    }
    printf("variant %d: procmgr_ability returned %d errno %d (%s)\n", v, r, r ? errno : 0, r ? strerror(errno) : "-");
    printf("as root, highest priority %d\n", highest());
    if (setgid(1001) || setuid(1001)) { perror("setuid"); return 1; }
    printf("after setuid(1001): highest priority %d\n", highest());
    { char *av[] = { argv[0], argv[1], "x", NULL }; fflush(stdout); execv("/data/kc/bin/p3_ceiling", av); printf("exec FAILED: %s\n", strerror(errno)); }
    return 0;
}
