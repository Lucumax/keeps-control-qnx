/* hostmon: an independent host-side monitor (Q4 item A).  Runs in WSL beside every trial.
 *
 * Q7 item 8: EVERY STAMP in the log is CLOCK_MONOTONIC_RAW, the clock no adjustment (adjtimex, NTP, a time service) can rate-change.  The
 * sleep itself stays on CLOCK_MONOTONIC (a supported absolute sleep): each 1 ms deadline is kept in RAW and translated to a MONOTONIC
 * deadline for the sleep (the translation is re-taken every wake-up, so a 10 percent rate difference between the two clocks cannot
 * accumulate), and lateness is RAW now minus the RAW deadline.
 * It sleeps to ABSOLUTE 1 ms deadlines and logs every wake-up that is late by more than the threshold
 * (default 2 ms): one line "mono_ns lateness_us" per gap, in the order they happen.  It does nothing else: no network, no disk
 * in the loop except the log line of a gap.  It does not look at the guest.  A host stall (a descheduled QEMU thread, a paused WSL2
 * virtual machine) also delays this process, so a guest miss that lines up with a host gap points to the host, and a guest miss
 * with a quiet host log points away from it.  A stall of only the QEMU thread (and not this process) is NOT seen: the log can
 * confirm a host pause, never rule one out.
 *
 * If the environment variables KC_QEMU_PID and KC_VCPU_TID name the QEMU process and its vCPU thread (tools/qnx/vcpu_tid.sh asks QEMU's
 * monitor for it), hostmon also reads that thread's scheduler statistics (/proc/PID/task/TID/schedstat) at every wake-up and logs
 *   "vwait mono_ns wait_us"   the time that thread spent runnable-but-not-running grew by more than the threshold since the last sample
 *   "vstall start_ns len_us wait_us state"   Q5 item A: CONTINUOUS LACK OF PROGRESS.  The thread's on-CPU time did not advance for
 *       len_us (more than the VSTALL threshold, default 30 ms, argument 4: an idle guest legitimately leaves its vCPU thread off the CPU
 *       for several ms between its timer ticks and 10 ms releases, so the 2 ms wake-up threshold would log far too many to be useful), measured from the last sample in which it did advance to the first one in which it did
 *       again, however punctual the samples in between were; wait_us is the runnable-but-waiting time that grew over the stall
 *       (host contention) and state the thread's scheduler state letter (S or D: blocked; R: runnable) seen during it.  The guest's
 *       timer tick makes the vCPU run for a few microseconds at least every millisecond, so a stall of several milliseconds is a stall
 *       of the guest's execution seen from outside, not an idle guest.
 *   "vflt mono_ns minor major"   a burst of page faults of the vCPU thread.
 * This is the QEMU thread's own view, which a gap of the monitor process alone cannot give.
 *
 *   hostmon LOGFILE [threshold_us] [seconds] [vstall_threshold_us]     runs until SIGTERM (or `seconds`)
 * The first line is "start mono_ns real_ns", the last "end mono_ns max_lateness_us wakeups". */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#define EINTR_FALLBACK EINTR

static volatile sig_atomic_t stop;
static void on_term(int s) { (void)s; stop = 1; }

static long long ns_of(const struct timespec *t) { return (long long)t->tv_sec * 1000000000ll + t->tv_nsec; }

/* the vCPU thread's schedstat: "run_ns wait_ns slices".  The thread is NAMED by the caller (KC_QEMU_PID and KC_VCPU_TID, from
 * tools/qnx/vcpu_tid.sh, which asks QEMU's own monitor); this program never guesses it by CPU time, so a busier QEMU helper thread
 * cannot be monitored in its place (Q6 item 10).  Without both variables there is no vCPU view and the start line lacks "vcpu". */
static char vstat_path[320];
static int open_vcpu(void)
{
    const char *pid = getenv("KC_QEMU_PID"), *tid = getenv("KC_VCPU_TID");
    char path[320];
    if (!pid || !*pid || !tid || !*tid || strspn(pid, "0123456789") != strlen(pid) || strspn(tid, "0123456789") != strlen(tid)) return -1;
    snprintf(vstat_path, sizeof vstat_path, "/proc/%s/task/%s/stat", pid, tid);
    snprintf(path, sizeof path, "/proc/%s/task/%s/schedstat", pid, tid);
    return open(path, O_RDONLY);
}

static int read_stat(int fd, long long *run, long long *wait)
{
    char b[96];
    ssize_t n = pread(fd, b, sizeof b - 1, 0);
    if (n <= 0) return -1;
    b[n] = 0;
    return sscanf(b, "%lld %lld", run, wait) == 2 ? 0 : -1;
}

/* minor and major page faults of the vCPU thread (field 10 and 12 of its stat): host memory pressure shows here, and the time the host
 * spends resolving a fault of the guest's memory is charged to the vCPU thread as RUN time, so schedstat cannot see it */
static int read_faults(long long *minf, long long *majf)
{
    char b[512], *p;
    int fd = open(vstat_path, O_RDONLY);
    ssize_t n;
    long long v[10];
    int i;
    if (fd < 0) return -1;
    n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return -1;
    b[n] = 0;
    p = strrchr(b, ')');
    if (!p) return -1;
    p += 2;
    for (i = 0; i < 10; i++) {
        char *q;
        while (*p == ' ') p++;
        if (i == 0) { p++; continue; }                  /* the state letter */
        v[i] = strtoll(p, &q, 10);
        if (q == p) return -1;
        p = q;
    }
    *minf = v[7]; *majf = v[9];
    return 0;
}

int main(int argc, char **argv)
{
    long long pf_min = 0, pf_maj = 0;
    int vfd = open_vcpu();
    long long pv_run = 0, pv_wait = 0, pv_t = 0;
    long long prog_t = 0, prog_wait = 0;                /* the last sample at which the vCPU's on-CPU time advanced, and its wait counter then */
    char stall_state = 0;
    FILE *f;
    long long thr_us = argc > 2 ? atoll(argv[2]) : 2000, end_ns = 0, max_us = 0, wakes = 0;
    long long vthr_us = argc > 4 ? atoll(argv[4]) : 30000;
    struct timespec next, now, rt, mono_now, raw_now;
    if (argc < 2) { fprintf(stderr, "usage: hostmon LOGFILE [threshold_us] [seconds]\n"); return 2; }
    f = fopen(argv[1], "w");
    if (!f) { perror("hostmon: log"); return 1; }
    setvbuf(f, NULL, _IOLBF, 0);
    signal(SIGTERM, on_term); signal(SIGINT, on_term);
    clock_gettime(CLOCK_MONOTONIC_RAW, &next);                       /* `next` is a RAW deadline from here on */
    clock_gettime(CLOCK_REALTIME, &rt);
    fprintf(f, "start %lld %lld%s\n", ns_of(&next), ns_of(&rt), vfd >= 0 ? " vcpu" : "");
    if (argc > 3) end_ns = ns_of(&next) + atoll(argv[3]) * 1000000000ll;
    while (!stop) {
        long long late_us;
        next.tv_nsec += 1000000;
        if (next.tv_nsec >= 1000000000) { next.tv_nsec -= 1000000000; next.tv_sec++; }
        for (;;) {                                                   /* sleep on MONOTONIC to the RAW deadline, translated now */
            struct timespec target;
            long long d_ns;
            clock_gettime(CLOCK_MONOTONIC_RAW, &raw_now);
            clock_gettime(CLOCK_MONOTONIC, &mono_now);
            d_ns = ns_of(&next) - ns_of(&raw_now);
            if (d_ns <= 0 || stop) break;
            target.tv_sec = mono_now.tv_sec + (mono_now.tv_nsec + d_ns) / 1000000000ll;
            target.tv_nsec = (mono_now.tv_nsec + d_ns) % 1000000000ll;
            if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target, NULL) != EINTR_FALLBACK) break;
        }
        clock_gettime(CLOCK_MONOTONIC_RAW, &now);
        wakes++;
        late_us = (ns_of(&now) - ns_of(&next)) / 1000;
        if (late_us > max_us) max_us = late_us;
        if (late_us > thr_us) {
            fprintf(f, "gap %lld %lld\n", ns_of(&next), late_us);     /* the deadline that was missed and by how much */
            next = now;                                              /* resume from now, not from a pile of overdue deadlines */
        }
        if (vfd >= 0) {
            long long r, w, t = ns_of(&now);
            if (read_stat(vfd, &r, &w) == 0) {
                if (pv_t) {
                    if ((w - pv_wait) / 1000 > thr_us) fprintf(f, "vwait %lld %lld\n", t, (w - pv_wait) / 1000);
                    if (r - pv_run >= 1000) {                           /* on-CPU time advanced by at least a microsecond: progress */
                        if ((t - prog_t) / 1000 > vthr_us)
                            fprintf(f, "vstall %lld %lld %lld %c\n", prog_t, (t - prog_t) / 1000, (w - prog_wait) / 1000, stall_state ? stall_state : '?');
                        prog_t = t; prog_wait = w; stall_state = 0;
                    } else if (!stall_state && (t - prog_t) / 1000 > vthr_us / 2) {
                        char sb[320], b2[256];
                        char *p;
                        FILE *sf;
                        snprintf(sb, sizeof sb, "%s", vstat_path);
                        sf = fopen(sb, "r");
                        if (sf) { if (fgets(b2, sizeof b2, sf) && (p = strrchr(b2, ')')) && p[1] == ' ') stall_state = p[2]; fclose(sf); }
                    }
                } else { prog_t = t; prog_wait = w; }
                pv_run = r; pv_wait = w; pv_t = t;
            }
        }
        if (vfd >= 0) {
            long long mi, ma;
            if (read_faults(&mi, &ma) == 0) {
                if (pf_min && ((mi - pf_min) >= 20 || (ma - pf_maj) >= 1)) fprintf(f, "vflt %lld %lld %lld\n", ns_of(&now), mi - pf_min, ma - pf_maj);
                pf_min = mi; pf_maj = ma;
            }
        }
        if (end_ns && ns_of(&now) > end_ns) break;
    }
    clock_gettime(CLOCK_MONOTONIC_RAW, &now);
    fprintf(f, "end %lld %lld %lld\n", ns_of(&now), max_us, wakes);
    return fclose(f) == 0 ? 0 : 1;
}
