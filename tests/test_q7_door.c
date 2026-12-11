/* T14 (Q7 item 1): the REAL target/door.h, compiled on the host with a shim for the QNX headers (tests/shim; HOST SIMULATION, not QNX).
 * The flood window's accepted count must END AT THE SAME INSTANT as the window's length: the count of accepts at the last flood request
 * handled, with that request's own handling included.  The old code set the endpoint once, at onset, so a door that accepted
 * everything during a flood reported zero accepts in the window.  Nothing here is a QNX measurement. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include "door.h"

uint64_t shim_cycles;
struct shim_qtime shim_qtime_v;

static int checks, failed;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; printf("  FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

#define CPS 1000000ull            /* 1 cycle = 1 microsecond */
#define PID 500
#define UID 1001

typedef struct { const uint8_t *b; size_t n; } msg_t;
static size_t rd(void *ctx, uint8_t *dst, size_t want)
{
    const msg_t *m = (const msg_t *)ctx;
    size_t n = m->n < want ? m->n : want;
    memcpy(dst, m->b, n);
    return n;
}

static int cnt_reads;
size_t count_rd(void *ctx, uint8_t *dst, size_t want)
{
    cnt_reads++;
    return rd(ctx, dst, want);
}

static kc_ctl_t ctl;
static mbox_t mb;
static uint8_t ringbuf[RING_HDR_SIZE + 4096 * RING_REC_SIZE];
static kc_ring_t ring;
static door_t d;

static void setup(void)
{
    memset(&ctl, 0, sizeof ctl); memset(&mb, 0, sizeof mb); memset(ringbuf, 0, sizeof ringbuf);
    ctl.cps = CPS;
    ctl.planner_uid = UID;
    atomic_store(&ctl.planner_pid, PID);
    atomic_store(&ctl.planner_gen, 1);
    atomic_store(&ctl.cur_gen, 1);
    atomic_store(&ctl.flood_auth_gen, 1);
    atomic_store(&ctl.flood_auth_stamp, 0);
    kc_ring_attach(&ring, ringbuf);
    shim_cycles = 1000;
    door_init(&d, &ctl, &mb, &ring);
}

static uint32_t seqno;
/* One valid-looking request from the registered planner at `now` (cycles).  Returns the envelope's verdict. */
static env_reason send(uint64_t now, int flood_src)
{
    env_cmd c;
    uint8_t b[ENV_MSG_MAX];
    msg_t m;
    memset(&c, 0, sizeof c);
    c.seq = ++seqno; c.generation = 1; c.timestamp = now;
    c.target_urad[0] = 1000000; c.target_urad[1] = -1900000;
    c.vel_req = 800; c.acc_req = 3000;
    m.n = env_encode(&c, b); m.b = b;
    shim_cycles = now;
    return door_write(&d, PID, UID, flood_src, rd, &m, m.n, now);
}

static uint32_t hdr32(int off) { uint32_t v; memcpy(&v, ringbuf + off, 4); return v; }

int main(void)
{
    uint64_t t, acc_at_last = 0, acc0 = 0;
    int first = 1;
    printf("T14: door.h flood window accepts (HOST SIMULATION, real door.h, shimmed QNX headers)\n");

    /* case 1: 1 request per millisecond for 3 s from the registered planner's flood thread; the envelope's bucket lets some through */
    setup(); seqno = 0;
    for (t = 2000; t < 2000 + 3 * CPS; t += 1000) {
        uint64_t before = d.env.accepted;
        send(t, 1);
        if (first) { acc0 = before; first = 0; }
        acc_at_last = d.env.accepted;
    }
    door_flood_publish(&d);
    CHECK(d.env.accepted > 20, "the envelope accepted some of the flood (test premise)");
    CHECK(hdr32(H_FLOOD_ACC) == (uint32_t)(acc_at_last - acc0), "window accepts = accepts at the last flood request minus at onset");
    CHECK(hdr32(H_FLOOD_ACC) > 0, "window accepts are not zero when the door accepted requests in the window (the old code read 0)");
    CHECK(hdr32(H_FLOOD_MS) >= 2990 && hdr32(H_FLOOD_MS) <= 3000, "window length ends at the last flood request");

    /* case 2: the window closes after a second with no flood request; a later accepted request from the planner changes neither number */
    {
        uint32_t acc_before = hdr32(H_FLOOD_ACC), ms_before = hdr32(H_FLOOD_MS);
        send(2000 + 3 * CPS + 2 * CPS, 0);          /* two seconds later, no flood source, still the registered planner */
        send(2000 + 3 * CPS + 2 * CPS + 1000, 1);   /* and a late flood-thread request */
        door_flood_publish(&d);
        CHECK(hdr32(H_FLOOD_ACC) == acc_before, "a request after the window closed does not change the accepts");
        CHECK(hdr32(H_FLOOD_MS) == ms_before, "nor the window length");
    }

    /* case 3: a door that accepts far too many (bucket opened wide, a TEST-ONLY mutation of the config) shows it in the header */
    setup(); seqno = 0; first = 1;
    d.env.cfg.bucket_rate = 1000000; d.env.cfg.bucket_burst = 1000000; d.env.tokens = (uint64_t)1000000 * CPS;
    for (t = 2000; t < 2000 + 2 * CPS; t += 1000) {
        uint64_t before = d.env.accepted;
        send(t, 1);
        if (first) { acc0 = before; first = 0; }
        acc_at_last = d.env.accepted;
    }
    door_flood_publish(&d);
    CHECK(hdr32(H_FLOOD_ACC) == (uint32_t)(acc_at_last - acc0), "an over-accepting door: the header carries the true window count");
    CHECK(hdr32(H_FLOOD_ACC) > 50 * (hdr32(H_FLOOD_MS) / 1000.0) + 10, "...and it exceeds 50 per second times the window plus 10, which the checker's bucket line fails");

    /* case 4 (Q7 item 9): the heartbeat test and the door share ONE read of the message */
    {
        static int reads;
        static uint8_t body[8];
        env_reason er = ENV_OK;
        int kind;
        msg_t m;
        setup(); seqno = 0;
        m.b = body; m.n = 8;
        memcpy(body, "KCHB", 4); memset(body + 4, 0, 4);
        reads = 0;
        kind = door_message(&d, PID, UID, 0, (ingress_read_fn)count_rd, &m, 8, 5000, &er);
        CHECK(kind == DOOR_MSG_HEARTBEAT && cnt_reads == 1, "a heartbeat from the registered planner is read once");
        memcpy(body, "XXXXXXXX", 8);
        cnt_reads = 0;
        kind = door_message(&d, PID, UID, 0, (ingress_read_fn)count_rd, &m, 8, 6000, &er);
        CHECK(kind == DOOR_MSG_WRITE && er == ENV_FORMAT, "an 8-byte write that is not a heartbeat goes to the door and is FORMAT");
        CHECK(cnt_reads == 1, "...after exactly ONE read of the message (the old code read it twice)");
        memcpy(body, "KCHB", 4);
        cnt_reads = 0;
        kind = door_message(&d, 77777, UID, 0, (ingress_read_fn)count_rd, &m, 8, 7000, &er);
        CHECK(kind == DOOR_MSG_ROGUE_HEARTBEAT && cnt_reads == 1, "a heartbeat from another pid is a rejected sender, one read");
        (void)reads;
    }
    printf("T14: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
