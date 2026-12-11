#define _GNU_SOURCE
/* T15 (Q7 item 7): the ring's writer gate is PER WRITER.  Real kc_qnx.h on the host with the QNX headers shimmed (HOST SIMULATION).
 *   - a writer killed inside an append (its in-flight count never comes back down) is identified by pid: when it is verified dead the
 *     gate check reports it as salvaged and zero live writers, so logd copies the ring; when it is alive it is a live writer and the
 *     copy is aborted;
 *   - the slots: one per process, a process finds its own again, a full table refuses (-1) instead of writing ungated;
 *   - an append is counted in the writer's own slot only, and is refused once the ring is closed. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "kc_qnx.h"
#include "kc_plan.h"

uint64_t shim_cycles;
struct shim_qtime shim_qtime_v;

static int checks, failed;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; printf("  FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

static kc_ctl_t ctl;
static uint8_t ringbuf[RING_HDR_SIZE + 64 * RING_REC_SIZE];

static int dead_alive(uint32_t pid, void *ctx) { (void)pid; (void)ctx; return 0; }
static int live_alive(uint32_t pid, void *ctx) { (void)pid; (void)ctx; return 1; }

int main(void)
{
    kc_ring_t r;
    uint32_t salv = 99;
    uint8_t rec[RING_REC_SIZE];
    int k;
    printf("T15: ring writer gate per writer (HOST SIMULATION, real kc_qnx.h, shimmed QNX headers)\n");
    memset(&ctl, 0, sizeof ctl); memset(ringbuf, 0, sizeof ringbuf);
    *(uint32_t *)(ringbuf + H_CAP) = 64;
    kc_ring_attach(&r, ringbuf);
    CHECK(kc_ring_gate(&r, &ctl) == 0, "a process claims a slot");
    CHECK(r.inflight == &ctl.ring_wfl[0] && atomic_load(&ctl.ring_wpid[0]) == (uint32_t)getpid(), "the first slot carries this pid");
    {   kc_ring_t r2;
        kc_ring_attach(&r2, ringbuf);
        CHECK(kc_ring_gate(&r2, &ctl) == 0 && r2.inflight == r.inflight, "the same process finds the same slot again"); }

    memset(rec, 0, sizeof rec); rec[4] = 1;
    kc_ring_put(&r, rec);
    CHECK(atomic_load(&ctl.ring_wfl[0]) == 0 && atomic_load(r.n) == 1, "an append leaves the slot's count at zero and the record in");

    /* a writer killed inside an append: its pid in slot 3, count 1, torn record (kind 0xFF) */
    atomic_store(&ctl.ring_wpid[3], 424242u); atomic_store(&ctl.ring_wfl[3], 1);
    CHECK(kc_ring_gate_check(&ctl, dead_alive, NULL, &salv) == 0 && salv == 1, "a dead writer inside an append: zero live, one salvaged");
    CHECK(kc_ring_gate_check(&ctl, live_alive, NULL, &salv) == 1 && salv == 0, "the same writer ALIVE: one live writer (the copy aborts)");
    atomic_store(&ctl.ring_wfl[3], 0);
    CHECK(kc_ring_gate_check(&ctl, live_alive, NULL, &salv) == 0 && salv == 0, "no append in flight: nothing live, nothing salvaged");

    atomic_store(&ctl.ring_closed, 1u);
    kc_ring_put(&r, rec);
    CHECK(atomic_load(r.n) == 1 && atomic_load(&ctl.ring_late_refused) == 1 && atomic_load(&ctl.ring_wfl[0]) == 0, "a closed ring refuses the append and the count returns to zero");

    /* a full table refuses */
    memset(&ctl, 0, sizeof ctl);
    for (k = 0; k < KC_RING_WRITERS; k++) atomic_store(&ctl.ring_wpid[k], 1000u + (uint32_t)k);
    kc_ring_attach(&r, ringbuf);
    CHECK(kc_ring_gate(&r, &ctl) == -1 && r.inflight == NULL, "a full writer table refuses instead of writing ungated");

    {   /* Q7 item 9: ring sizing is checked before it is converted */
        uint32_t n, cap;
        CHECK(kc_ring_capacity(60.0, 10000000ull, &n, &cap) == 0 && n == 6000 && cap == 2u * 6000 + 8192 + 128 * 61, "a 60 s run at 10 ms: 6000 releases and the capacity formula");
        CHECK(kc_ring_capacity(600.0, 20000000ull, &n, &cap) == 0 && cap == 2u * 30000 + 8192 + 128 * 601, "a 10 minute run at 20 ms grows the capacity with the duration");
        CHECK(kc_ring_capacity(3600.0, 1ull, &n, &cap) == -1, "3600 s at 1 ns would overflow 32 bits: refused");
        CHECK(kc_ring_capacity(1e12, 10000000ull, &n, &cap) == -1, "a huge duration is refused");
        CHECK(kc_ring_capacity(60.0, 0ull, &n, &cap) == -1, "a zero period is refused");
        CHECK(kc_ring_capacity(0.0, 10000000ull, &n, &cap) == -1 && kc_ring_capacity(-5.0, 10000000ull, &n, &cap) == -1, "zero or negative duration is refused");
        CHECK(kc_ring_capacity(3600.0, 100000ull, &n, &cap) == -1, "36 million releases are refused (above 4 million)");
        CHECK(kc_ring_capacity(0.0 / 0.0, 10000000ull, &n, &cap) == -1, "NaN is refused");
    }
    {   /* Q7 item 9: plan names, malformed plans and the snapshot */
        kc_plan p, q;
        FILE *f;
        const char *P = "t15_plan.txt", *S = "t15_plan_snap.txt";
        f = fopen(P, "w"); fputs("# comment\n\napproach 0.5 -1.3 0.8 6 1.6\nlift_2-b 0.2 0.1 0.8 6 1.2\n", f); fclose(f);
        CHECK(kc_plan_load(&p, P) == 0 && p.n == 2 && !strcmp(p.wp[1].name, "lift_2-b"), "a good plan loads");
        CHECK(kc_plan_save(&p, S) == 0 && kc_plan_load(&q, S) == 0 && q.n == 2 && q.wp[0].th[0] == p.wp[0].th[0] && q.wp[1].dur_s == p.wp[1].dur_s &&
              kc_plan_fingerprint(&p, 0, "-", 0, 0) == kc_plan_fingerprint(&q, 0, "-", 0, 0), "the saved snapshot loads back to the same plan and fingerprint");
        f = fopen(P, "w"); fputs("app\"oach 0.5 -1.3 0.8 6 1.6\n", f); fclose(f);
        CHECK(kc_plan_load(&p, P) == -1, "a name with a quote is refused");
        f = fopen(P, "w"); fputs("approach} 0.5 -1.3 0.8 6 1.6\n", f); fclose(f);
        CHECK(kc_plan_load(&p, P) == -1, "a name with a brace is refused");
        f = fopen(P, "w"); fputs("a_name_of_sixteen 0.5 -1.3 0.8 6 1.6\n", f); fclose(f);
        CHECK(kc_plan_load(&p, P) == -1, "a name longer than 15 is refused, not cut");
        f = fopen(P, "w"); fputs("ok 0.5 -1.3 0.8 6 1.6\nbroken line here\n", f); fclose(f);
        CHECK(kc_plan_load(&p, P) == -1 && p.n == 0, "one malformed line refuses the whole plan");
        f = fopen(P, "w"); fputs("ok 0.5 -1.3 0.8 6 1.6 extra\n", f); fclose(f);
        CHECK(kc_plan_load(&p, P) == -1, "a seventh field is refused");
        remove(P); remove(S);
    }
    printf("T15: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
