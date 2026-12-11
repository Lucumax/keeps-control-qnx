/* seqlock.h: the single-writer / single-reader setpoint mailbox of SPEC
 * section 6.1 item 4, in C11.  Header only, no OS calls.
 *
 * Every payload word is a C11 `_Atomic uint32_t` accessed with
 * memory_order_relaxed, so no payload access is a data race (the standard
 * seqlock pattern).  Ordering comes from the stamp:
 *
 *   writer: store stamp odd (relaxed); fence(release); store each payload
 *           word (relaxed); store stamp even with release  (stamp LAST);
 *   reader: load stamp with acquire (retry if odd); load each payload word
 *           (relaxed) into a local copy; fence(acquire); load stamp again
 *           (relaxed).  Accept only if both loads are equal and even, the
 *           checksum word holds and the generation is current.  At most two
 *           attempts, then the last good setpoint.  A setpoint older than
 *           S (default 100 ms) expires: the controller then brakes to HOLD.
 *
 * The record layout is 8 words: seq, generation, accept stamp (lo, hi),
 * target theta1, theta2 (signed micro-radians), vel_req | acc_req << 16,
 * checksum (FNV-1a over words 0..6).
 *
 * Stamp width (R1 finding 7, R2 finding 9).  The stamp advances by 2 per publication.  A
 * 32-bit stamp repeats after 2^31 publications, and a reader suspended across
 * exactly that many could see the same even stamp twice around a torn copy,
 * leaving only the checksum between it and a torn accept.  So:
 *   - when C11 `_Atomic unsigned long long` is always lock-free on the target
 *     (ATOMIC_LLONG_LOCK_FREE == 2, and tested on the object itself at run time
 *     by mbox_lock_free()) the stamp is 64 bits and cannot repeat in any run;
 *   - otherwise the stamp stays 32 bits and the writer REFUSES the
 *     publication number 2^31 - 1 and every one after it (mbox_write returns
 *     0): a mailbox may take at most MBOX_MAX_PUBLICATIONS publications in its
 *     lifetime, after which the owner must create a new one.  Within that
 *     bound the stamp never repeats.  KC_MBOX_FORCE_STAMP32 selects this path
 *     for testing.
 */
#ifndef KC_SEQLOCK_H
#define KC_SEQLOCK_H

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#define MBOX_WORDS 8
#define MBOX_ATTEMPTS 2

/* The stamp's C type is chosen so that the lock-free macro describes THAT type (R2):
 * ATOMIC_LLONG_LOCK_FREE is about `long long`, and `uint64_t` may be `unsigned long`
 * (LP64), so the 64-bit stamp is `unsigned long long`; ATOMIC_INT_LOCK_FREE is about
 * `int`, so the 32-bit stamp is `unsigned int`.  The macro is only a compile-time
 * hint: mbox_lock_free() asks atomic_is_lock_free() about the actual objects, and
 * T5 and hostsim refuse to run when it says no. */
#if defined(ATOMIC_LLONG_LOCK_FREE) && ATOMIC_LLONG_LOCK_FREE == 2 && !defined(KC_MBOX_FORCE_STAMP32)
#define MBOX_STAMP_BITS 64
typedef unsigned long long mbox_stamp_t;
_Static_assert(sizeof(mbox_stamp_t) == 8, "64-bit mailbox stamp must be 8 bytes");
#else
#define MBOX_STAMP_BITS 32
typedef unsigned int mbox_stamp_t;
_Static_assert(sizeof(mbox_stamp_t) == 4, "32-bit mailbox stamp must be 4 bytes");
/* publication number 2^31 - 1 would bring the even stamp back to a value a
 * suspended reader may hold; the writer stops one short */
#define MBOX_MAX_PUBLICATIONS 0x7ffffffeu
#endif

typedef struct {
    uint32_t seq;
    uint32_t gen;
    uint64_t stamp;        /* acceptance time, cycles */
    int32_t th_urad[2];
    uint16_t vel_req;      /* mrad/s */
    uint16_t acc_req;      /* mrad/s^2 */
} mbox_payload_t;

typedef struct {
    _Atomic mbox_stamp_t stamp;             /* odd while the writer is inside */
    _Atomic uint32_t w[MBOX_WORDS];
#if MBOX_STAMP_BITS == 32
    uint32_t publications;                  /* writer only: lifetime count against MBOX_MAX_PUBLICATIONS */
#endif
} mbox_t;

static inline uint32_t mbox_checksum(const uint32_t w[MBOX_WORDS - 1])
{
    uint32_t h = 2166136261u;
    int i, b;
    for (i = 0; i < MBOX_WORDS - 1; i++)
        for (b = 0; b < 4; b++) {
            h ^= (w[i] >> (8 * b)) & 0xffu;
            h *= 16777619u;
        }
    return h;
}

static inline void mbox_pack(const mbox_payload_t *p, uint32_t w[MBOX_WORDS])
{
    w[0] = p->seq;
    w[1] = p->gen;
    w[2] = (uint32_t)(p->stamp & 0xffffffffu);
    w[3] = (uint32_t)(p->stamp >> 32);
    w[4] = (uint32_t)p->th_urad[0];
    w[5] = (uint32_t)p->th_urad[1];
    w[6] = (uint32_t)p->vel_req | ((uint32_t)p->acc_req << 16);
    w[7] = mbox_checksum(w);
}

static inline void mbox_unpack(const uint32_t w[MBOX_WORDS], mbox_payload_t *p)
{
    p->seq = w[0];
    p->gen = w[1];
    p->stamp = (uint64_t)w[2] | ((uint64_t)w[3] << 32);
    p->th_urad[0] = (int32_t)w[4];
    p->th_urad[1] = (int32_t)w[5];
    p->vel_req = (uint16_t)(w[6] & 0xffffu);
    p->acc_req = (uint16_t)(w[6] >> 16);
}

/* Run-time check on the ACTUAL objects (the stamp and every payload word): 1 only
 * when atomic_is_lock_free() says yes for all of them.  A lock would be taken from
 * the controller's release otherwise, so a caller must refuse to run on 0. */
static inline int mbox_lock_free(mbox_t *m)
{
    int i, ok = atomic_is_lock_free(&m->stamp) ? 1 : 0;
    for (i = 0; i < MBOX_WORDS; i++)
        if (!atomic_is_lock_free(&m->w[i])) ok = 0;
    return ok;
}

/* Empty mailbox: a consistent record of generation 0, which is never current,
 * so a reader sees "no setpoint" rather than a checksum failure. */
static inline void mbox_init(mbox_t *m)
{
    uint32_t w[MBOX_WORDS];
    int i;
    mbox_payload_t z;
    memset(&z, 0, sizeof z);
    mbox_pack(&z, w);
    atomic_store_explicit(&m->stamp, 0u, memory_order_relaxed);
    for (i = 0; i < MBOX_WORDS; i++) atomic_store_explicit(&m->w[i], w[i], memory_order_relaxed);
#if MBOX_STAMP_BITS == 32
    m->publications = 0;
#endif
}

/* Single writer only.  Returns 1 when published; 0 only for a 32-bit-stamp
 * mailbox that has used up MBOX_MAX_PUBLICATIONS (nothing is written). */
static inline int mbox_write(mbox_t *m, const mbox_payload_t *p)
{
    uint32_t w[MBOX_WORDS];
    mbox_stamp_t s;
    int i;
#if MBOX_STAMP_BITS == 32
    if (m->publications >= MBOX_MAX_PUBLICATIONS) return 0;
    m->publications++;
#endif
    mbox_pack(p, w);
    s = atomic_load_explicit(&m->stamp, memory_order_relaxed);
    atomic_store_explicit(&m->stamp, s + 1u, memory_order_relaxed);   /* odd  */
    atomic_thread_fence(memory_order_release);
    for (i = 0; i < MBOX_WORDS; i++)
        atomic_store_explicit(&m->w[i], w[i], memory_order_relaxed);
    atomic_store_explicit(&m->stamp, s + 2u, memory_order_release);   /* even, last */
    return 1;
}

/* TEST HOOK for T5: a writer that freezes inside the record.  Leaves the
 * stamp odd with only the first nwords payload words replaced. */
static inline void mbox_write_frozen(mbox_t *m, const mbox_payload_t *p, int nwords)
{
    uint32_t w[MBOX_WORDS];
    mbox_stamp_t s;
    int i;
    mbox_pack(p, w);
    s = atomic_load_explicit(&m->stamp, memory_order_relaxed);
    atomic_store_explicit(&m->stamp, s + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    for (i = 0; i < nwords && i < MBOX_WORDS; i++)
        atomic_store_explicit(&m->w[i], w[i], memory_order_relaxed);
}

typedef enum {
    MBOX_READ_OK = 0,
    MBOX_READ_ODD,       /* writer inside the record */
    MBOX_READ_CHANGED,   /* stamp moved while copying */
    MBOX_READ_CHECKSUM,  /* both stamps equal but checksum fails (must never happen) */
    MBOX_READ_GEN        /* consistent copy, but not the current generation */
} mbox_read_result;

/* One attempt. */
static inline mbox_read_result mbox_read_once(mbox_t *m, uint32_t cur_gen, mbox_payload_t *out)
{
    uint32_t w[MBOX_WORDS];
    mbox_stamp_t s1, s2;
    int i;
    s1 = atomic_load_explicit(&m->stamp, memory_order_acquire);
    if (s1 & 1u) return MBOX_READ_ODD;
    for (i = 0; i < MBOX_WORDS; i++)
        w[i] = atomic_load_explicit(&m->w[i], memory_order_relaxed);
    atomic_thread_fence(memory_order_acquire);
    s2 = atomic_load_explicit(&m->stamp, memory_order_relaxed);
    if (s1 != s2) return MBOX_READ_CHANGED;
    if (mbox_checksum(w) != w[MBOX_WORDS - 1]) return MBOX_READ_CHECKSUM;
    mbox_unpack(w, out);
    if (out->gen != cur_gen) return MBOX_READ_GEN;
    return MBOX_READ_OK;
}

typedef enum {
    MBOX_FRESH = 0,      /* a new consistent, current-generation record */
    MBOX_LAST_GOOD,      /* both attempts failed or nothing new; last good, not expired */
    MBOX_EXPIRED,        /* last good is older than S: the controller must brake */
    MBOX_NONE            /* no usable setpoint for the current generation */
} mbox_status;

typedef struct {
    mbox_payload_t last_good;
    int have_good;
    /* counters */
    uint64_t reads, fresh, fallbacks, expired, none;
    uint64_t odd, changed, checksum_fail, wrong_gen;
} mbox_reader_t;

static inline void mbox_reader_init(mbox_reader_t *r)
{
    memset(r, 0, sizeof *r);
}

/* One controller read.  now and S_cycles are in the run's clock cycles. */
static inline mbox_status mbox_poll(mbox_reader_t *r, mbox_t *m, uint64_t now,
                                    uint32_t cur_gen, uint64_t S_cycles,
                                    mbox_payload_t *out)
{
    int attempt, got = 0;
    mbox_payload_t cand;
    r->reads++;
    for (attempt = 0; attempt < MBOX_ATTEMPTS && !got; attempt++) {
        mbox_read_result rr = mbox_read_once(m, cur_gen, &cand);
        switch (rr) {
        case MBOX_READ_OK: got = 1; break;
        case MBOX_READ_ODD: r->odd++; break;
        case MBOX_READ_CHANGED: r->changed++; break;
        case MBOX_READ_CHECKSUM: r->checksum_fail++; break;
        case MBOX_READ_GEN: r->wrong_gen++; got = 0; attempt = MBOX_ATTEMPTS; break;
        }
    }
    if (got) {
        r->last_good = cand;
        r->have_good = 1;
        r->fresh++;
    } else {
        r->fallbacks++;
    }
    /* The last good setpoint is usable only for the current generation. */
    if (!r->have_good || r->last_good.gen != cur_gen) {
        r->none++;
        return MBOX_NONE;
    }
    if (now > r->last_good.stamp && now - r->last_good.stamp > S_cycles) {
        r->expired++;
        return MBOX_EXPIRED;
    }
    *out = r->last_good;
    return got ? MBOX_FRESH : MBOX_LAST_GOOD;
}

#endif
