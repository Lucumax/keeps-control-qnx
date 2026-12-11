/* ring.h: writer for the evidence ring dump (SPEC section 6.2).
 * Format is documented in docs/RING_FORMAT.md.  Little-endian, explicit
 * byte offsets, no struct overlays.  Host simulation only. */
#ifndef KC_RING_H
#define KC_RING_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RING_HDR_SIZE 320
#define RING_REC_SIZE 32
#define RING_VERSION 2    /* 2: identity fields in the header, SRC records (docs/RING_FORMAT.md) */

enum { REC_COMMIT = 0, REC_EVENT = 1, REC_MISSED = 2, REC_SRC = 3, REC_SAMPLE = 4 };
enum { BUILD_UNSPECIFIED = 0, BUILD_BOUNDED = 1, BUILD_SHARED = 2 };
enum { M_RUN = 0, M_BRAKE = 1, M_HOLD = 2 };
/* event codes (stored in the id field of an event record) */
enum { EV_FAULT_REQ = 1, EV_FAULT_OBS = 2, EV_DETECT = 3, EV_FENCE = 4,
       EV_ALERT = 5, EV_RESPAWN = 6, EV_KILL = 7,
       EV_TRIAL = 8,         /* a = seed, c = plan fingerprint (R2: matched plans and seeds across builds) */
       EV_CEILING = 9,       /* Q4: a = generation, b = 1 when the planner's priority/limit probe found no violation, c = failed-attempt bits */
       EV_MANIFEST0 = 10,    /* Q4: the first 16 bytes of the trial manifest's sha256 (a, b, c little-endian) */
       EV_MANIFEST1 = 11,    /* the last 16 bytes */
       EV_DOOR_STATS = 12,   /* Q4 item 4: written by logd after the door has stopped: a = accepted commands that carried the flood's invalid tag, b = accepted, c = received */
       EV_PHASE_OBS = 13,    /* Q4 item 3: the injector saw the first command of a phase accepted: stamp = its acceptance stamp, a = phase index + 1, b = its sequence number;
                              * Q5: c = the command's target (urad, joint 1 in the low 32 bits, joint 2 in the high 32), which must be the named waypoint's */
       EV_CLEANUP = 14,      /* Q5 item 1: the supervisor scanned for the planner uid's processes after a loss: a = generation, b = how many were still there (0 = verified clean) */
       EV_INVALID_APPLIED = 15, /* Q5 item 3: the door's own classifier called an APPLIED command invalid: a = its sequence number, b = the class, c = its stamp */
       EV_DOOR_CLASS = 16,
       EV_FAULT_DISPATCH = 17 }; /* Q7 item 3: written by the SUPERVISOR when the fault was actually delivered (the signal call returned success; for a flood, when the exposure was authorised):
                                  * stamp = that instant, a = fault type, b = generation, c = the request's sequence number.  The scored offset is judged on this stamp, never on FAULT_REQ. */ /* Q5 item 3: written by logd after the door stopped: a = requests the classifier called invalid, b = called valid, c = applied although called invalid */
/* fault types (event argument a) */
enum { FT_NONE = 0, FT_KILL = 1, FT_HANG = 2, FT_FLOOD = 3, FT_FREEZE = 4 };

typedef struct {
    uint8_t *buf;          /* records only */
    uint32_t n, cap, dropped;
} ring_t;

static void ring_init(ring_t *r, uint32_t cap)
{
    r->buf = (uint8_t *)calloc(cap, RING_REC_SIZE);
    r->n = 0; r->cap = cap; r->dropped = 0;
}

static void rp16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void rp32(uint8_t *p, uint32_t v) { int i; for (i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void rp64(uint8_t *p, uint64_t v) { int i; for (i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void rpd(uint8_t *p, double d) { uint64_t u; memcpy(&u, &d, 8); rp64(p, u); }

static int16_t ring_sat16(double v)
{
    if (v > 32767.0) return 32767;
    if (v < -32768.0) return -32768;
    return (int16_t)(v >= 0 ? v + 0.5 : v - 0.5);
}
static int32_t ring_sat32(double v)
{
    if (v > 2147483647.0) return 2147483647;
    if (v < -2147483648.0) return (int32_t)(-2147483647 - 1);
    return (int32_t)(v >= 0 ? v + 0.5 : v - 0.5);
}

static uint8_t *ring_slot(ring_t *r)
{
    if (r->n >= r->cap) { r->dropped++; return NULL; }
    return r->buf + (size_t)(r->n++) * RING_REC_SIZE;
}

/* A commit: output u (rad/s^2) and the plant state it was computed from. */
static void ring_commit(ring_t *r, uint32_t id, uint64_t stamp, const double out[2],
                        const double th[2], const double om[2],
                        uint8_t gen, uint8_t mode, uint8_t src_gen)
{
    uint8_t *p = ring_slot(r);
    if (!p) return;
    rp32(p + 0, id);
    p[4] = REC_COMMIT; p[5] = gen; p[6] = mode; p[7] = src_gen;
    rp64(p + 8, stamp);
    rp16(p + 16, (uint16_t)ring_sat16(out[0] * 1e3));
    rp16(p + 18, (uint16_t)ring_sat16(out[1] * 1e3));
    rp32(p + 20, (uint32_t)ring_sat32(th[0] * 1e6));
    rp32(p + 24, (uint32_t)ring_sat32(th[1] * 1e6));
    rp16(p + 28, (uint16_t)ring_sat16(om[0] * 1e4));
    rp16(p + 30, (uint16_t)ring_sat16(om[1] * 1e4));
}

static void ring_event(ring_t *r, uint32_t code, uint64_t stamp, uint32_t a, uint32_t b, uint64_t c)
{
    uint8_t *p = ring_slot(r);
    if (!p) return;
    rp32(p + 0, code);
    p[4] = REC_EVENT;
    rp64(p + 8, stamp);
    rp32(p + 16, a);
    rp32(p + 20, b);
    rp64(p + 24, c);
}

static inline void ring_missed(ring_t *r, uint32_t id, uint64_t stamp, uint8_t gen)
{
    uint8_t *p = ring_slot(r);
    if (!p) return;
    rp32(p + 0, id);
    p[4] = REC_MISSED; p[5] = gen;
    rp64(p + 8, stamp);
}

/* SRC record (version 2): the command a RUN commit is sourced from.  Written
 * just before the first commit that applies it (and before the first RUN commit
 * after any BRAKE or HOLD).  `seq` and `gen` are the command's own; `accept` is
 * the stamp at which the door stored it in the mailbox; `apply_id` is the
 * release ID of the commit it first applies to. */
static void ring_src(ring_t *r, uint32_t seq, uint8_t gen, uint64_t accept, uint32_t apply_id)
{
    uint8_t *p = ring_slot(r);
    if (!p) return;
    rp32(p + 0, seq);
    p[4] = REC_SRC; p[5] = gen;
    rp64(p + 8, accept);
    rp32(p + 16, apply_id);
}

/* SAMPLE record (Q4): the instant the plant state logged in commit `id` was taken (the controller's
 * clock read at the start of the release), so the checker can use the true sample-to-sample interval
 * instead of the commit-to-commit interval. */
static inline void ring_sample(ring_t *r, uint32_t id, uint64_t sample_stamp, uint8_t gen)
{
    uint8_t *p = ring_slot(r);
    if (!p) return;
    rp32(p + 0, id);
    p[4] = REC_SAMPLE; p[5] = gen;
    rp64(p + 8, sample_stamp);
}

/* FNV-1a, 64 bit: the plan fingerprint written into the TRIAL event (an opaque identity: equal
 * fingerprints mean the same waypoint plan and fault schedule). */
static uint64_t ring_fnv64(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t i;
    for (i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

/* A run ID or label is printed in the checker's banner: printable ASCII only,
 * and never the verdict phrase.  Returns 1 if acceptable. */
static int ring_text_ok(const char *s, size_t maxlen)
{
    char low[96];
    size_t i, j = 0, n = strlen(s);
    int space = 0;
    if (n == 0 || n > maxlen) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7e) return 0;
        if (c == ' ') { if (space) continue; space = 1; } else space = 0;
        if (j + 1 < sizeof low) low[j++] = (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
    }
    low[j] = 0;
    return strstr(low, "0 missed") == NULL;
}

typedef struct {
    uint8_t build, fault;           /* BUILD_*, observed fault type FT_* (0 none) */
    uint32_t flood_min_rx;          /* slowest second received during the flood, 0 if none */
    uint32_t flood_accepted;        /* accepted during the flood window */
    uint32_t flood_ms;              /* flood window length */
    uint64_t cps, t0, period;
    uint32_t total_releases;
    uint64_t clamp_count;
    const char *run_id, *label;
    int32_t goal_urad[2];
    uint32_t stale_ms;
    double scene[12];      /* L1 L2 w bx0 by0 bx1 by1 jmin0 jmax0 jmin1 jmax1 amax */
} ring_meta;

static int ring_write_file(const ring_t *r, const ring_meta *m, const char *path)
{
    uint8_t h[RING_HDR_SIZE];
    FILE *f;
    int i;
    memset(h, 0, sizeof h);
    memcpy(h, "KCRING01", 8);
    rp32(h + 8, RING_VERSION);
    rp32(h + 12, RING_REC_SIZE);
    rp64(h + 16, m->cps);
    rp64(h + 24, m->t0);
    rp64(h + 32, m->period);
    rp32(h + 40, r->n);
    rp32(h + 44, r->cap);
    rp32(h + 48, r->dropped);
    rp32(h + 52, m->total_releases);
    rp64(h + 56, m->clamp_count);
    strncpy((char *)h + 64, m->run_id, 31);
    strncpy((char *)h + 96, m->label, 95);
    rp32(h + 192, (uint32_t)m->goal_urad[0]);
    rp32(h + 196, (uint32_t)m->goal_urad[1]);
    rp32(h + 200, m->stale_ms);
    h[304] = m->build;
    h[305] = m->fault;
    rp32(h + 308, m->flood_min_rx);
    rp32(h + 312, m->flood_accepted);
    rp32(h + 316, m->flood_ms);
    for (i = 0; i < 12; i++) rpd(h + 208 + 8 * i, m->scene[i]);
    f = fopen(path, "wb");
    if (!f) return -1;
    fwrite(h, 1, sizeof h, f);
    fwrite(r->buf, RING_REC_SIZE, r->n, f);
    fclose(f);
    return 0;
}

#endif
