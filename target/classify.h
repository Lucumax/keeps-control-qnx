/* classify.h: the door's OWN judgement of every request (Q5 item 3).  Portable C11, no OS calls.
 *
 * The envelope (envelope.c) decides what is applied.  This is a second, separately written classifier of the same
 * request: it parses the bytes itself, shares no code with envelope_check() or the ingress adapter, and calls a request
 * INVALID only when it is provably so.  The door then LINKS the two: a request that is applied although this classifier
 * called it invalid is a violation, whatever tag the sender put on it and whatever the envelope believes.  That catches a
 * mutant that skips any one check (the sequence check, the staleness check, the sender check) without relying on the
 * planner to label its own requests.
 *
 * It uses the exact admission limits of the specification (staleness 50 ms, a timestamp ahead of the door's clock is stale) and the
 * same `now` and the same bytes as the envelope (the door reads the message once), so a request the real envelope applies is never
 * called invalid.  It does not judge the token bucket or the keep-out box (a valid request may be refused for those; they are
 * checked from the applied commands by host/check.py).
 *
 * Wire format: docs/SPEC section 6.1 item 2 (envelope.h documents the offsets). */
#ifndef KC_CLASSIFY_H
#define KC_CLASSIFY_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    KC_CL_VALID = 0,      /* not provably invalid */
    KC_CL_SENDER,         /* not the registered planner of the current generation */
    KC_CL_FORMAT,         /* length, magic, version, type, reserved word or check word wrong */
    KC_CL_SEQ,            /* zero, or not above the last applied sequence number of this generation */
    KC_CL_GEN,            /* another generation than the current one */
    KC_CL_STALE,          /* older than twice the envelope's window, or from the future */
    KC_CL_JOINT,          /* a target outside the joint limits */
    KC_CL_VEL,            /* velocity request zero or above the limit */
    KC_CL_ACCEL,          /* acceleration request zero or above the limit */
    KC_CL_COUNT
} kc_class;

static inline const char *kc_class_name(unsigned c)
{
    static const char *const n[KC_CL_COUNT] = { "valid", "sender", "format", "seq", "gen", "stale", "joint", "vel", "accel" };
    return c < KC_CL_COUNT ? n[c] : "?";
}

static inline uint32_t kc_cl_fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}
static inline uint32_t kc_cl_u32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline uint64_t kc_cl_u64(const uint8_t *p) { return (uint64_t)kc_cl_u32(p) | ((uint64_t)kc_cl_u32(p + 4) << 32); }

/* `buf` holds `got` bytes (at most 64) of a write that declared `declared` bytes.  `last_seq` is the last applied sequence number
 * of generation `cur_gen`.  Returns the class; *seq_out (when not NULL) gets the sequence number if the frame was parseable. */
static inline kc_class kc_classify(const uint8_t *buf, size_t got, size_t declared, int sender_ok, uint32_t cur_gen,
                                   uint32_t last_seq, uint64_t now, uint64_t cps, uint32_t *seq_out)
{
    uint32_t seq, gen;
    uint64_t ts;
    int32_t t0, t1;
    unsigned vel, acc;
    if (seq_out) *seq_out = 0;
    if (!sender_ok) return KC_CL_SENDER;
    if (declared != 40 || got != 40 || !buf) return KC_CL_FORMAT;
    if (buf[0] != 0x43 || buf[1] != 0x4B || buf[2] != 1 || buf[3] != 1) return KC_CL_FORMAT;
    if (kc_cl_u32(buf + 12) != 0 || kc_cl_u32(buf + 36) != kc_cl_fnv(buf, 36)) return KC_CL_FORMAT;
    seq = kc_cl_u32(buf + 4); gen = kc_cl_u32(buf + 8); ts = kc_cl_u64(buf + 16);
    t0 = (int32_t)kc_cl_u32(buf + 24); t1 = (int32_t)kc_cl_u32(buf + 28);
    vel = (unsigned)buf[32] | ((unsigned)buf[33] << 8);
    acc = (unsigned)buf[34] | ((unsigned)buf[35] << 8);
    if (seq_out) *seq_out = seq;
    if (seq == 0 || (gen == cur_gen && seq <= last_seq)) return KC_CL_SEQ;
    if (gen != cur_gen) return KC_CL_GEN;
    if (ts > now || now - ts > cps / 20u) return KC_CL_STALE;          /* SPEC: older than 50 ms, or from the future (the exact admission limit, Q6 item 3) */
    if (t0 < -1500000 || t0 > 3000000 || t1 < -3200000 || t1 > 100000) return KC_CL_JOINT;   /* SPEC joint limits, micro-radians */
    if (vel == 0 || vel > 1000) return KC_CL_VEL;
    if (acc == 0 || acc > 6000) return KC_CL_ACCEL;
    return KC_CL_VALID;
}

#endif
