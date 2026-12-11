/* Probe 4a: N timer releases at 5 ms, commit stamps logged with ClockCycles().  Evidence for "runs", not a qualification (that is 4b). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
int main(int argc, char **argv) {
    uint32_t n = argc > 1 ? strtoul(argv[1], 0, 0) : 10000; const char *out = argc > 2 ? argv[2] : NULL;
    const uint64_t P_NS = 5000000ull; uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    uint64_t *s = calloc(n, sizeof *s); if (!s) { perror("calloc"); return 1; }
    if (mlockall(MCL_CURRENT | MCL_FUTURE)) perror("mlockall (continuing)");
    struct sched_param sp = { .sched_priority = 60 };
    int e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp); if (e) printf("setschedparam: %s\n", strerror(e));
    int ch = ChannelCreate(0), co = ConnectAttach(0, 0, ch, _NTO_SIDE_CHANNEL, 0); if (ch == -1 || co == -1) { perror("channel"); return 1; }
    struct sigevent ev; SIGEV_PULSE_INIT(&ev, co, 60, _PULSE_CODE_MINAVAIL, 0);
    timer_t t; if (timer_create(CLOCK_MONOTONIC, &ev, &t)) { perror("timer_create"); return 1; }
    struct itimerspec it = { .it_value = { 0, (long)P_NS }, .it_interval = { 0, (long)P_NS } };
    uint64_t t0 = ClockCycles(); if (timer_settime(t, 0, &it, NULL)) { perror("timer_settime"); return 1; }
    for (uint32_t i = 0; i < n; i++) { struct _pulse p; if (MsgReceivePulse(ch, &p, sizeof p, NULL) == -1) { perror("pulse"); return 1; } s[i] = ClockCycles(); }
    double per = (double)cps * P_NS / 1e9, mx = 0, mn = 1e18; uint32_t gap = 0, back = 0;
    for (uint32_t i = 1; i < n; i++) { if (s[i] <= s[i-1]) { back++; continue; } double d = (double)(s[i] - s[i-1]); if (d > mx) mx = d; if (d < mn) mn = d; if (d > 1.5 * per) gap++; }
    if (out) { FILE *f = fopen(out, "w"); if (f) { fprintf(f, "# cycles_per_sec %llu t0 %llu\n", (unsigned long long)cps, (unsigned long long)t0); for (uint32_t i = 0; i < n; i++) fprintf(f, "%u %llu\n", i, (unsigned long long)s[i]); fclose(f); } }
    printf("cps %llu; interval ms mean %.4f min %.4f max %.4f; gaps over 1.5 P: %u; clock backwards: %u\n", (unsigned long long)cps, (double)(s[n-1]-s[0])/(n-1)/cps*1e3, mn/cps*1e3, mx/cps*1e3, gap, back);
    printf("PROBE 4a %s: %u releases stamped\n", back ? "DROP" : "GO", n); return back != 0;
}
