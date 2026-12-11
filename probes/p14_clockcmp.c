/* Probe 14 (Q5 freeze tests): does the guest see a freeze in its own clocks?
 * Every 1 ms (absolute CLOCK_MONOTONIC deadlines) it reads ClockCycles() and CLOCK_MONOTONIC and, whenever the wake-up was late by more
 * than the threshold (default 2 ms), prints "gap mono_ns lateness_us cycles_delta_ns mono_delta_ns": the guest's own two clocks over the
 * same interval.  If the guest was frozen from the outside (the host stopped the vCPU), the question is whether both clocks jump
 * together (the guest cannot tell) or only one does.  The host side of the same interval comes from hostmon (vstall) and calib.py.
 *   p14_clockcmp [seconds] [threshold_us]      prints to stdout; the caller keeps the output under private/
 * Build: qcc -Vgcc_ntox86_64 -o p14_clockcmp probes/p14_clockcmp.c.  Not part of the verdict. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

static long long ns(const struct timespec *t) { return (long long)t->tv_sec * 1000000000ll + t->tv_nsec; }

int main(int argc, char **argv)
{
    long long secs = argc > 1 ? atoll(argv[1]) : 60, thr_us = argc > 2 ? atoll(argv[2]) : 2000;
    uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec, c_prev, c;
    struct timespec next, now;
    long long m_prev, end, gaps = 0, wakes = 0;
    clock_gettime(CLOCK_MONOTONIC, &next);
    m_prev = ns(&next);
    end = m_prev + secs * 1000000000ll;
    c_prev = ClockCycles();
    printf("start %lld cps %llu\n", m_prev, (unsigned long long)cps);
    for (;;) {
        long long late_us, m;
        next.tv_nsec += 1000000;
        if (next.tv_nsec >= 1000000000) { next.tv_nsec -= 1000000000; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        c = ClockCycles();
        clock_gettime(CLOCK_MONOTONIC, &now);
        m = ns(&now);
        wakes++;
        late_us = (m - ns(&next)) / 1000;
        if (late_us > thr_us) {
            printf("gap %lld %lld %lld %lld\n", m, late_us, (long long)((c - c_prev) * 1000000000ull / cps), m - m_prev);
            gaps++;
            next = now;
        }
        c_prev = c; m_prev = m;
        if (m > end) break;
    }
    printf("end %lld gaps %lld wakes %lld\n", m_prev, gaps, wakes);
    return 0;
}
