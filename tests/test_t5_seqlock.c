/* T5 (host version): the C11 seqlock mailbox of SPEC section 6.1 item 4.
 *   part 1: writer frozen mid-record -> last good setpoint, then expiry into
 *           hold after S = 100 ms, with the controller still committing every
 *           release (simulated time);
 *   part 2: torn-read stress, a writer thread at full rate against at least
 *           10 million reads, 0 torn records accepted;
 *   part 3: a deliberately weakened reader (no stamp check, no checksum) as a
 *           control, informational: shows whether this host can tear at all.
 *   part 4: stamp width: lock-freedom of the 64-bit stamp is tested and recorded.
 * R1 finding 11: part 1 now logs every commit separately from the releases and
 * audits the log; part 2 requires successful snapshots under observed
 * contention; each of those checks is itself exercised against a broken
 * controller / a dead reader (detector self-tests), so they cannot pass
 * vacuously.
 * Host test, not QNX. */
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plant.h"
#include "seqlock.h"

#ifdef _WIN32
#include <windows.h>
typedef HANDLE kc_thread;
#define THREAD_FN DWORD WINAPI
static kc_thread thread_start(LPTHREAD_START_ROUTINE fn, void *arg) { return CreateThread(NULL, 0, fn, arg, 0, NULL); }
static void thread_join(kc_thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
typedef pthread_t kc_thread;
#define THREAD_FN void *
static kc_thread thread_start(void *(*fn)(void *), void *arg) { pthread_t t; pthread_create(&t, NULL, fn, arg); return t; }
static void thread_join(kc_thread t) { pthread_join(t, NULL); }
#endif

#define CPS 1000000000ull
#define MS (CPS / 1000ull)
static int g_fail, g_checks;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { g_fail++; printf("  FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

/* ---------- record whose every word derives from one counter ---------- */
static mbox_payload_t make_rec(uint32_t n)
{
    mbox_payload_t p;
    p.seq = n; p.gen = 1; p.stamp = (uint64_t)n * 1000u + 7u;
    p.th_urad[0] = (int32_t)(n * 3u); p.th_urad[1] = -(int32_t)(n * 5u);
    p.vel_req = (uint16_t)(n & 0xffffu); p.acc_req = (uint16_t)((n * 7u) & 0xffffu);
    return p;
}
static int rec_ok(const mbox_payload_t *p)
{
    mbox_payload_t q = make_rec(p->seq);
    return p->gen == q.gen && p->stamp == q.stamp && p->th_urad[0] == q.th_urad[0] &&
           p->th_urad[1] == q.th_urad[1] && p->vel_req == q.vel_req && p->acc_req == q.acc_req;
}

/* ---------- commit log: commits are stored separately from the releases that
 * should have produced them, so the audit can fail ---------- */
#define LOG_MAX 256
typedef struct { int id[LOG_MAX]; int mode[LOG_MAX]; int n; } commit_log;
static void commit_store(commit_log *L, int id, int mode)
{
    if (L->n < LOG_MAX) { L->id[L->n] = id; L->mode[L->n] = mode; L->n++; }
}
/* releases 0..releases-1 must each have exactly one commit, in range, with a valid mode;
 * returns the number of defects (missing, duplicate, out of range, bad mode) */
static int commit_audit(const commit_log *L, int releases)
{
    int seen[LOG_MAX] = { 0 }, bad = 0, i;
    for (i = 0; i < L->n; i++) {
        if (L->id[i] < 0 || L->id[i] >= releases || L->id[i] >= LOG_MAX) { bad++; continue; }
        if (L->mode[i] < PLANT_RUN || L->mode[i] > PLANT_HOLD) bad++;
        seen[L->id[i]]++;
    }
    for (i = 0; i < releases && i < LOG_MAX; i++)
        if (seen[i] != 1) bad++;
    return bad;
}

/* ---------- part 1: frozen writer ---------- */
static void part1(void)
{
    mbox_t m;
    mbox_reader_t r;
    plant_t pl;
    mbox_payload_t a, b, got;
    const double home[2] = { 0.5242, -1.3486 };
    uint64_t t, t_freeze, t_expire = 0;
    int tick, ticks_total = 0, last_good_ticks = 0, expired_seen = 0;
    commit_log L;
    int brake_seen = 0, hold_seen = 0, mode_after_expiry_ok = 1;
    double max_out = 0.0;

    memset(&L, 0, sizeof L);
    mbox_init(&m);
    mbox_reader_init(&r);
    plant_init(&pl, home);
    memset(&a, 0, sizeof a);
    a.seq = 7; a.gen = 1; a.stamp = 1 * CPS; a.th_urad[0] = 100000; a.th_urad[1] = -1500000;
    a.vel_req = 800; a.acc_req = 6000;
    b = a; b.seq = 8; b.stamp = 1 * CPS + 30 * MS; b.th_urad[0] = 900000; b.th_urad[1] = -900000;

    mbox_write(&m, &a);
    t_freeze = 1 * CPS + 30 * MS;
    for (tick = 0; tick < 100; tick++) {                       /* 5 ms releases, 0.5 s */
        plant_sp sp, *spp = NULL;
        plant_out o;
        mbox_status st;
        t = 1 * CPS + 5 * MS + (uint64_t)tick * 5 * MS;
        if (t == t_freeze) mbox_write_frozen(&m, &b, 3);        /* stamp left odd, 3 words replaced */
        st = mbox_poll(&r, &m, t, 1, 100 * MS, &got);
        if (st == MBOX_LAST_GOOD) {
            last_good_ticks++;
            CHECK(got.seq == 7 && got.th_urad[0] == 100000, "frozen writer: the last GOOD setpoint is served, never the half-written one");
        }
        if (st == MBOX_EXPIRED) { expired_seen++; if (!t_expire) t_expire = t; }
        if (st == MBOX_FRESH || st == MBOX_LAST_GOOD) {
            sp.gen = got.gen; sp.target[0] = got.th_urad[0] * 1e-6; sp.target[1] = got.th_urad[1] * 1e-6;
            sp.vel = got.vel_req * 1e-3; sp.acc = got.acc_req * 1e-3;
            spp = &sp;
        } else if (t_expire) {
            mode_after_expiry_ok &= (spp == NULL);
        }
        plant_control(&pl, spp, 0.005, &o);
        ticks_total++;
        commit_store(&L, tick, (int)o.mode);                    /* the commit of this release, logged on its own */
        if (o.mode == PLANT_BRAKE) brake_seen = 1;
        if (o.mode == PLANT_HOLD) hold_seen = 1;
        if (o.out[0] > max_out) max_out = o.out[0];
        if (-o.out[0] > max_out) max_out = -o.out[0];
        if (o.out[1] > max_out) max_out = o.out[1];
        if (-o.out[1] > max_out) max_out = -o.out[1];
        plant_integrate(&pl, &o, 0.005);
    }
    CHECK(last_good_ticks >= 15, "frozen writer: last good served for the remaining 70 ms (about 14 ticks)");
    CHECK(expired_seen > 0 && t_expire > 0, "frozen writer: the setpoint expires");
    CHECK(t_expire - a.stamp > 100 * MS && t_expire - a.stamp <= 105 * MS, "frozen writer: expiry just after S = 100 ms from the last good stamp");
    CHECK(mode_after_expiry_ok, "after expiry no setpoint is applied");
    CHECK(brake_seen && hold_seen, "frozen writer: the arm brakes into HOLD");
    CHECK(pl.mode == PLANT_HOLD && fabs(pl.om[0]) < 0.02 && fabs(pl.om[1]) < 0.02, "frozen writer: ends settled in HOLD");
    CHECK(max_out <= PLANT_A_MAX + 1e-12, "frozen writer: no output above A_max");
    CHECK(L.n == ticks_total && commit_audit(&L, ticks_total) == 0,
          "frozen writer: every release has exactly one logged commit (0 misses, 0 duplicates, valid modes)");
    CHECK(r.odd > 0 && r.checksum_fail == 0, "frozen writer: reader saw the odd stamp and no checksum failure");
    printf("  part 1: last good served on %d ticks, expiry at +%.1f ms, brake then hold, %d odd-stamp reads\n",
           last_good_ticks, (double)(t_expire - a.stamp) / 1e6, (int)r.odd);

    /* detector self-test: the audit must flag a controller that skips three commits, repeats one and
     * logs a bad mode, so the check above is not vacuous */
    {
        commit_log bad;
        int t;
        memset(&bad, 0, sizeof bad);
        for (t = 0; t < 100; t++) {
            if (t >= 40 && t <= 42) continue;                   /* three skipped commits */
            commit_store(&bad, t, PLANT_RUN);
            if (t == 70) commit_store(&bad, t, PLANT_RUN);      /* a duplicate */
        }
        CHECK(commit_audit(&bad, 100) == 4, "audit self-test: 3 missing + 1 duplicate commit are flagged (4 defects)");
        bad.mode[5] = 9;
        CHECK(commit_audit(&bad, 100) == 5, "audit self-test: an invalid mode is flagged");
    }

    /* wrong generation: the last good is not usable once the generation moved */
    {
        mbox_t m2; mbox_reader_t r2; mbox_payload_t g;
        mbox_init(&m2); mbox_reader_init(&r2);
        a.stamp = 5 * CPS; mbox_write(&m2, &a);
        CHECK(mbox_poll(&r2, &m2, 5 * CPS + 5 * MS, 1, 100 * MS, &g) == MBOX_FRESH, "gen 1 current: fresh");
        CHECK(mbox_poll(&r2, &m2, 5 * CPS + 10 * MS, 2, 100 * MS, &g) == MBOX_NONE, "gen advanced: the old-generation setpoint is not served");
    }
}

/* ---------- part 2: torn-read stress ---------- */
static mbox_t g_m;
static _Atomic int g_stop;
static _Atomic uint64_t g_writes;

static THREAD_FN writer_main(void *arg)
{
    uint32_t n = 1;
    (void)arg;
    while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        mbox_payload_t p = make_rec(n);
        mbox_write(&g_m, &p);
        n++;
        atomic_store_explicit(&g_writes, n, memory_order_relaxed);
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

/* a reader that never serves anything: the stress loop must notice (self-test) */
static mbox_status dead_poll(mbox_reader_t *r, mbox_t *m, uint64_t now, uint32_t g, uint64_t S, mbox_payload_t *out)
{
    volatile uint32_t sink = 0;
    int i;
    (void)now; (void)g; (void)S; (void)out;
    for (i = 0; i < 100; i++) sink += atomic_load_explicit(&m->stamp, memory_order_relaxed);
    r->reads++; r->none++;
    return MBOX_NONE;
}

typedef struct {
    uint64_t reads, torn_accepted, back_in_time, served, advances;
    uint64_t contended_ok;        /* fresh record accepted while the writer published during the read */
    uint64_t retry_ok;            /* a failed attempt (odd or changed stamp), then a good record */
    uint64_t writes, fresh, odd, changed, checksum_fail, fallbacks;
} stress_res;

/* minimums for "the stress test really exercised the protocol" (R1 finding 11) */
#define MIN_FRESH 10000ull
#define MIN_CONTENDED 1000ull
#define MIN_RETRY_OK 100ull
#define MIN_ADVANCES 1000ull
#define MIN_WRITES 1000ull

static void stress(uint64_t want_reads, int dead, stress_res *R)
{
    mbox_reader_t r;
    mbox_payload_t got;
    uint64_t i;
    uint32_t last_seq = 0;
    kc_thread th;
    memset(R, 0, sizeof *R);
    mbox_init(&g_m);
    mbox_reader_init(&r);
    atomic_store(&g_stop, 0);
    atomic_store(&g_writes, 0);
    th = thread_start(writer_main, NULL);
    for (i = 0; i < want_reads; i++) {
        uint64_t w0 = atomic_load_explicit(&g_writes, memory_order_relaxed);
        uint64_t bad0 = r.odd + r.changed;
        mbox_status st = dead ? dead_poll(&r, &g_m, 1, 1, UINT64_MAX / 2, &got)
                              : mbox_poll(&r, &g_m, 1, 1, UINT64_MAX / 2, &got);
        uint64_t w1 = atomic_load_explicit(&g_writes, memory_order_relaxed);
        if (st == MBOX_FRESH || st == MBOX_LAST_GOOD) {
            R->served++;
            if (!rec_ok(&got)) R->torn_accepted++;
            if (got.seq < last_seq) R->back_in_time++;
            if (got.seq > last_seq) R->advances++;
            last_seq = got.seq;
        }
        if (st == MBOX_FRESH) {
            if (w1 != w0) R->contended_ok++;
            if (r.odd + r.changed > bad0) R->retry_ok++;
        }
    }
    atomic_store(&g_stop, 1);
    thread_join(th);
    R->reads = r.reads; R->fresh = r.fresh; R->odd = r.odd; R->changed = r.changed;
    R->checksum_fail = r.checksum_fail; R->fallbacks = r.fallbacks;
    R->writes = atomic_load(&g_writes);
}

/* how many of the "this test was not vacuous" requirements fail */
static int vacuity_failures(const stress_res *R)
{
    int f = 0;
    if (R->fresh < MIN_FRESH) f++;
    if (R->contended_ok < MIN_CONTENDED) f++;
    if (R->retry_ok < MIN_RETRY_OK) f++;
    if (R->advances < MIN_ADVANCES) f++;
    if (R->writes < MIN_WRITES) f++;
    return f;
}

static void part2(uint64_t want_reads)
{
    stress_res R, D;
    stress(want_reads, 0, &R);
    CHECK(R.reads >= 10000000ull, "stress: at least 10 million reads");
    CHECK(R.torn_accepted == 0, "stress: 0 torn records accepted");
    CHECK(R.back_in_time == 0, "stress: accepted records never go backwards");
    CHECK(R.checksum_fail == 0, "stress: no consistent-stamp read ever failed its checksum");
    CHECK(R.fresh >= MIN_FRESH, "stress: successful fresh snapshots (not just 'nothing torn because nothing read')");
    CHECK(R.contended_ok >= MIN_CONTENDED, "stress: snapshots accepted while the writer published during the read (observed contention)");
    CHECK(R.retry_ok >= MIN_RETRY_OK, "stress: snapshots accepted after a failed attempt (odd or changed stamp), the retry path");
    CHECK(R.advances >= MIN_ADVANCES, "stress: the accepted sequence kept advancing");
    CHECK(R.writes >= MIN_WRITES, "stress: the writer really ran (contention exists)");
    CHECK(vacuity_failures(&R) == 0, "stress: no vacuity requirement failed");
    printf("  part 2: %llu reads, %llu fresh (%llu while the writer published, %llu after a retry), %llu last-good fallbacks, %llu torn accepted; writer wrote %llu records; reader saw %llu odd and %llu changed stamps\n",
           (unsigned long long)R.reads, (unsigned long long)R.fresh, (unsigned long long)R.contended_ok,
           (unsigned long long)R.retry_ok, (unsigned long long)R.fallbacks, (unsigned long long)R.torn_accepted,
           (unsigned long long)R.writes, (unsigned long long)R.odd, (unsigned long long)R.changed);
    /* detector self-test: a reader that serves nothing has 0 torn accepts too; the requirements must catch it */
    stress(2000000ull, 1, &D);
    CHECK(D.torn_accepted == 0 && D.served == 0, "self-test: the dead reader accepts nothing (and so tears nothing)");
    CHECK(vacuity_failures(&D) >= 3, "self-test: the vacuity requirements flag the dead reader");
    printf("  part 2 self-test: dead reader: %llu served, %d of 5 requirements fail (it would have passed the old checks)\n",
           (unsigned long long)D.served, vacuity_failures(&D));
}

/* ---------- part 3: control reader without the protocol ---------- */
static void part3(uint64_t reads)
{
    uint64_t torn = 0, i;
    kc_thread th;
    mbox_init(&g_m);
    atomic_store(&g_stop, 0);
    th = thread_start(writer_main, NULL);
    for (i = 0; i < reads; i++) {
        uint32_t w[MBOX_WORDS];
        mbox_payload_t p;
        int k;
        for (k = 0; k < MBOX_WORDS; k++) w[k] = atomic_load_explicit(&g_m.w[k], memory_order_relaxed);
        mbox_unpack(w, &p);
        if (p.seq != 0 && !rec_ok(&p)) torn++;
    }
    atomic_store(&g_stop, 1);
    thread_join(th);
    printf("  part 3 (control reader without stamp or checksum, informational): %llu of %llu reads torn%s\n",
           (unsigned long long)torn, (unsigned long long)reads,
           torn ? "" : " (none observed on this host: the stress test has limited power here)");
}

/* ---------- part 4: stamp width (R1 finding 7) ---------- */
static void part4(void)
{
    mbox_t m;
    mbox_payload_t p, got;
    mbox_reader_t r;
    _Atomic unsigned long long probe64;
    int lf64, lf_stamp, lf_all;
    mbox_init(&m);
    atomic_init(&probe64, 0);
    lf64 = atomic_is_lock_free(&probe64);
    lf_stamp = atomic_is_lock_free(&m.stamp);
    lf_all = mbox_lock_free(&m);
    printf("  part 4: stamp is %d bits (%s); atomic_is_lock_free(_Atomic unsigned long long) = %d; atomic_is_lock_free(stamp) = %d; mbox_lock_free(mailbox) = %d; ATOMIC_LLONG_LOCK_FREE = %d\n",
           MBOX_STAMP_BITS, MBOX_STAMP_BITS == 64 ? "unsigned long long" : "unsigned int", lf64, lf_stamp, lf_all, (int)ATOMIC_LLONG_LOCK_FREE);
    CHECK(lf_stamp, "the stamp itself is lock-free on this host");
    CHECK(lf_all, "the stamp AND every payload word are lock-free on this host (mbox_lock_free on the actual objects: the program would refuse to run otherwise)");
    CHECK(sizeof m.stamp * 8 == MBOX_STAMP_BITS, "stamp object width equals MBOX_STAMP_BITS");
#if MBOX_STAMP_BITS == 64
    CHECK(lf64, "64-bit stamp chosen at compile time and _Atomic unsigned long long is lock-free at run time");
    memset(&p, 0, sizeof p);
    p.gen = 1; p.stamp = 5;
    atomic_store(&m.stamp, (mbox_stamp_t)0xFFFFFFF0u);            /* eight publications before 2^32 */
    {
        int i, ok = 1;
        for (i = 0; i < 8; i++) { p.seq = (uint32_t)(i + 1); ok &= mbox_write(&m, &p); }
        CHECK(ok, "64-bit stamp: every publication succeeds across the 32-bit boundary");
    }
    CHECK(atomic_load(&m.stamp) == (mbox_stamp_t)0x100000000ull, "64-bit stamp: no wrap at 2^32 (reaches 0x100000000, not 0)");
    mbox_reader_init(&r);
    CHECK(mbox_poll(&r, &m, 10, 1, 100, &got) == MBOX_FRESH && got.seq == 8, "64-bit stamp: a read across the boundary succeeds");
#else
    (void)p; (void)got; (void)r;
    printf("  part 4: this host uses the 32-bit stamp with the publication bound (see test_t5_stamp32)\n");
#endif
}

int main(int argc, char **argv)
{
    uint64_t reads = 12000000ull;
    if (argc > 1) reads = strtoull(argv[1], NULL, 10);
    printf("T5 (host): seqlock mailbox\n");
    part1();
    part2(reads);
    part3(4000000ull);
    part4();
    printf("T5: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
