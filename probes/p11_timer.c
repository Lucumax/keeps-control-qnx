/* Probe 11 (Q4 item 8): does TIMER_PRECISE matter for an absolute one-shot CLOCK_MONOTONIC timer on QNX 8.0, and does
 * the clock period do anything?  Four variants of the release timer the controller uses, lateness of each pulse measured
 * with ClockCycles().  Usage: p11_timer PERIOD_MS COUNT  (root; run on the guest).  Prints one line per variant to
 * stdout; the numbers are QNX measurements and stay under private/ (licence 4.6(i)). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <errno.h>
#include <sched.h>
#include <pthread.h>
#include <signal.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void run(const char *name, int precise, int period_us, long pms, int count)
{
    struct _clockperiod np, op;
    struct sigevent ev;
    struct timespec m;
    timer_t tm;
    int ch = ChannelCreate(0), co = ConnectAttach(0, 0, ch, _NTO_SIDE_CHANNEL, 0), k;
    uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec, c0, mono0, pns = (uint64_t)pms * 1000000ull;
    double *late = malloc(sizeof(double) * count);
    int have_op = 0;
    if (period_us) {
        memset(&np, 0, sizeof np); np.nsec = (uint64_t)period_us * 1000u;
        if (ClockPeriod(CLOCK_REALTIME, &np, &op, 0) == 0) have_op = 1; else printf("%s: ClockPeriod failed: %s\n", name, strerror(errno));
    }
    SIGEV_PULSE_INIT(&ev, co, 60, _PULSE_CODE_MINAVAIL, 0);
    timer_create(CLOCK_MONOTONIC, &ev, &tm);
    c0 = ClockCycles(); clock_gettime(CLOCK_MONOTONIC, &m);
    mono0 = (uint64_t)m.tv_sec * 1000000000ull + (uint64_t)m.tv_nsec + 5000000ull;
    for (k = 0; k < count; k++) {
        struct itimerspec it;
        struct _pulse pu;
        uint64_t ns = mono0 + (uint64_t)k * pns, now;
        memset(&it, 0, sizeof it);
        it.it_value.tv_sec = (time_t)(ns / 1000000000ull); it.it_value.tv_nsec = (long)(ns % 1000000000ull);
        if (timer_settime(tm, TIMER_ABSTIME | (precise ? TIMER_PRECISE : 0), &it, NULL)) { printf("%s: settime failed %s\n", name, strerror(errno)); break; }
        MsgReceivePulse(ch, &pu, sizeof pu, NULL);
        now = ClockCycles();
        late[k] = ((double)(now - (c0 + (uint64_t)((double)(5000000ull + (uint64_t)k * pns) * (double)cps / 1e9))) / (double)cps) * 1e6;
    }
    qsort(late, k, sizeof(double), cmp);
    printf("%-26s n %d  p50 %8.1f us  p99 %8.1f us  max %8.1f us\n", name, k, late[k / 2], late[(k * 99) / 100], late[k - 1]);
    if (have_op) ClockPeriod(CLOCK_REALTIME, &op, NULL, 0);
    timer_delete(tm); ConnectDetach(co); ChannelDestroy(ch); free(late);
}

int main(int argc, char **argv)
{
    long pms = argc > 1 ? atol(argv[1]) : 10;
    int n = argc > 2 ? atoi(argv[2]) : 400, rep;
    struct sched_param sp;
    struct _clockperiod cp;
    memset(&sp, 0, sizeof sp); sp.sched_priority = 60;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (ClockPeriod(CLOCK_REALTIME, NULL, &cp, 0) == 0) printf("clock period now %llu ns\n", (unsigned long long)cp.nsec);
    for (rep = 0; rep < 3; rep++) {
        run("abs", 0, 0, pms, n);
        run("abs+PRECISE", 1, 0, pms, n);
        run("abs+period100us", 0, 100, pms, n);
        run("abs+PRECISE+period100us", 1, 100, pms, n);
    }
    return 0;
}
