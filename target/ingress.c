/* ingress.c: see ingress.h.  Portable C11, no OS calls. */
#include "ingress.h"
#include <string.h>

#ifdef INGRESS_MUTANT_UNBOUNDED_READ
#define INGRESS_BUF 4096
#else
#define INGRESS_BUF INGRESS_READ_CAP
#endif

void ingress_init(ingress_t *g, envelope_t *env, uint32_t planner_pid)
{
    g->env = env;
    g->planner_pid = planner_pid;
}

void ingress_set_planner(ingress_t *g, uint32_t planner_pid)
{
    g->planner_pid = planner_pid;
}

env_reason ingress_write(ingress_t *g, uint32_t sender_pid, uint32_t sender_gen,
                         ingress_read_fn rd, void *ctx, size_t declared_len,
                         uint64_t now, env_cmd *out)
{
    uint8_t buf[INGRESS_BUF];
    size_t want = declared_len < sizeof buf ? declared_len : sizeof buf;
    size_t got = 0, len;
    int framed;
    envelope_t *e = g->env;

    memset(buf, 0, sizeof buf);          /* nothing past the bytes actually read is ever stale data */

    /* 1. bounded read: never more than the buffer, which is the 64-byte cap */
    if (want > 0 && rd) {
        got = rd(ctx, buf, want);
        if (got > want) got = (size_t)-1;            /* a callback that claims more than it was asked for: broken framing */
    }
    /* Framing (R2): the declared length is the message length, and the bytes actually read must
     * be exactly that many.  Over the cap, short, or over-delivered: FORMAT.  Such a write is never
     * forwarded as a shorter (or otherwise different) message that happens to be valid. */
    framed = declared_len <= INGRESS_READ_CAP && got == declared_len;

    /* 2. sender identity (kernel-supplied pid and generation, not payload) */
#ifndef INGRESS_MUTANT_NO_SENDER_CHECK
    if (g->planner_pid == 0 || sender_pid != g->planner_pid) {
        e->received++;
        envelope_count_reject(e, ENV_SENDER);
        return ENV_SENDER;
    }
    if (sender_gen != e->cur_gen) {
        e->received++;
        envelope_count_reject(e, ENV_STALE_GEN);
        return ENV_STALE_GEN;
    }
#else
    (void)sender_pid; (void)sender_gen;
#endif

#ifdef INGRESS_MUTANT_SHORT_FORWARD
    /* the R1 behaviour: forward the length actually read when it is not over the cap */
    framed = 1;
    len = declared_len > INGRESS_READ_CAP ? declared_len : (got == (size_t)-1 ? want : got);
#else
    /* a framing error goes to the envelope as a length no command has, so it takes its token
     * and is counted FORMAT in the one place that counts rejects */
    len = framed ? declared_len : INGRESS_BAD_LEN;
#endif
    (void)framed;

    /* 3. the envelope: token bucket first, then format ... keep-out */
#ifdef INGRESS_MUTANT_ACCEPT_ONE_INVALID
    /* TEST ONLY (Q4 item 4): a door that APPLIES the first command the envelope refused when the sender tagged it invalid (bit 31
     * of the sequence number).  The scored verdict must FAIL on it. */
    {
        static int mutated;
        env_reason rr = envelope_check(e, buf, len, now, out);
        uint32_t sq, gn, tg0, tg1;
        uint64_t ts;
        uint16_t vr, ar;
        if (rr != ENV_OK && !mutated && len == ENV_CMD_LEN) {
            memcpy(&sq, buf + 4, 4);
            if (sq & 0x80000000u) {
                memcpy(&gn, buf + 8, 4); memcpy(&ts, buf + 16, 8); memcpy(&tg0, buf + 24, 4); memcpy(&tg1, buf + 28, 4);
                memcpy(&vr, buf + 32, 2); memcpy(&ar, buf + 34, 2);
                memset(out, 0, sizeof *out);
                out->seq = sq; out->generation = gn; out->timestamp = ts;
                out->target_urad[0] = (int32_t)tg0; out->target_urad[1] = (int32_t)tg1; out->vel_req = vr; out->acc_req = ar;
                mutated = 1;
                return ENV_OK;
            }
        }
        return rr;
    }
#else
    return envelope_check(e, buf, len, now, out);
#endif
}

typedef struct { const uint8_t *p; size_t n; } buf_src;

static size_t buf_read(void *ctx, uint8_t *dst, size_t want)
{
    buf_src *s = (buf_src *)ctx;
    size_t n = want < s->n ? want : s->n;
    if (n) memcpy(dst, s->p, n);
    return n;
}

env_reason ingress_write_buf(ingress_t *g, uint32_t sender_pid, uint32_t sender_gen,
                             const uint8_t *raw, size_t len, uint64_t now, env_cmd *out)
{
    buf_src s;
    s.p = raw;
    s.n = len;
    return ingress_write(g, sender_pid, sender_gen, buf_read, &s, len, now, out);
}
