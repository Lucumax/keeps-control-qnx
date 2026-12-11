/* T13 (Q5 item 3): the door's independent request classifier (target/classify.h) against the real envelope.
 *   - every kind of invalid request the planner's flood sends is classified invalid, with the right class;
 *   - the classifier never calls invalid anything the envelope applies (a fuzz of mutated commands);
 *   - the link: a request the envelope APPLIES while the classifier calls it invalid is a violation.  Built with
 *     -DENVELOPE_MUTANT_NO_SEQ_CHECK the envelope applies the sequence-zero request, and the link must catch it
 *     (the build then expects exactly that; the normal build expects no violation).  Portable; no QNX. */
#include <stdio.h>
#include <string.h>
#include "envelope.h"
#include "ingress.h"
#include "classify.h"

static int checks, failed;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; printf("  FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

#define CPS 1000000000ull

static env_cmd good(uint32_t seq, uint64_t now)
{
    env_cmd c;
    memset(&c, 0, sizeof c);
    c.seq = seq; c.generation = 1; c.timestamp = now;
    c.target_urad[0] = 1000000; c.target_urad[1] = -1900000;       /* inside the joint limits, far from the box */
    c.vel_req = 800; c.acc_req = 3000;
    return c;
}

/* One request through the envelope and the classifier; returns the envelope's verdict, *cls the classifier's, and counts a violation. */
static int violations;
static env_reason door(envelope_t *e, uint32_t *last_seq, const uint8_t *b, size_t len, uint64_t now, int sender_ok, kc_class *cls)
{
    env_cmd out;
    env_reason r;
    *cls = kc_classify(b, len > 64 ? 65 : len, len, sender_ok, e->cur_gen, *last_seq, now, CPS, NULL);
    r = envelope_check(e, b, len, now, &out);
    if (r == ENV_OK) {
        if (*cls != KC_CL_VALID) violations++;
        if (out.seq > *last_seq) *last_seq = out.seq;
    }
    return r;
}

int main(void)
{
    envelope_t e;
    envelope_cfg cfg;
    uint32_t last = 0;
    uint64_t now = 5 * CPS;
    uint8_t b[ENV_MSG_MAX + 8];
    env_cmd c;
    kc_class k;
    unsigned i, n_ok = 0;
    printf("T13 door classifier (Q5 item 3)\n");
    envelope_cfg_default(&cfg, CPS);
    envelope_init(&e, &cfg, now, 1);

    c = good(1, now); env_encode(&c, b);
    CHECK(door(&e, &last, b, ENV_CMD_LEN, now, 1, &k) == ENV_OK && k == KC_CL_VALID, "a valid command: applied, classified valid");

    /* each invalid kind the flood sends, each judged on its own against the same state */
    now += CPS / 50;
    c = good(2, now); env_encode(&c, b); b[0] ^= 0x55;
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_FORMAT, "bad magic is FORMAT");
    c = good(2, now); env_encode(&c, b);
    CHECK(kc_classify(b, 17, 17, 1, 1, last, now, CPS, NULL) == KC_CL_FORMAT, "a short write is FORMAT");
    CHECK(kc_classify(b, 40, 41, 1, 1, last, now, CPS, NULL) == KC_CL_FORMAT, "declared 41, read 40: FORMAT");
    CHECK(kc_classify(b, 65, 65, 1, 1, last, now, CPS, NULL) == KC_CL_FORMAT, "65 bytes is FORMAT");
    c = good(0, now); env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_SEQ, "sequence zero (untagged!) is SEQ");
    c = good(1, now); env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_SEQ, "a sequence number not above the last applied is SEQ");
    c = good(5, now); c.generation = 2; env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_GEN, "the wrong generation is GEN");
    c = good(5, now - CPS * 4 / 10); env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_STALE, "400 ms old is STALE");
    c = good(5, now - CPS * 75 / 1000); env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_STALE, "75 ms old, untagged, is STALE (the exact limit is 50 ms)");
    c = good(5, now - CPS * 45 / 1000); env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_VALID, "45 ms old is still valid");
    c = good(5, now + CPS); env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_STALE, "a timestamp from the future is STALE");
    c = good(5, now); c.target_urad[0] = 3500000; env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_JOINT, "a target outside the joint limits is JOINT");
    c = good(5, now); c.vel_req = 4000; env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_VEL, "velocity over the limit is VEL");
    c = good(5, now); c.acc_req = 0; env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_ACCEL, "acceleration zero is ACCEL");
    c = good(5, now); env_encode(&c, b);
    CHECK(kc_classify(b, 40, 40, 0, 1, last, now, CPS, NULL) == KC_CL_SENDER, "a valid command from anybody but the registered planner is SENDER");
    for (i = 0; i < 40; i++) b[i] = (uint8_t)(i * 37 + 11);
    CHECK(kc_classify(b, 40, 40, 1, 1, last, now, CPS, NULL) == KC_CL_FORMAT, "random bytes are FORMAT");

    /* the classifier is conservative: whatever the envelope APPLIES it calls valid (fuzz: mutate one field of a valid command) */
    {
        uint32_t seqno = 100, rs = 12345u;
        for (i = 0; i < 4000; i++) {
            envelope_t e2;
            uint32_t l2 = 0;
            env_reason r;
            envelope_init(&e2, &cfg, now, 1);
            rs = rs * 1664525u + 1013904223u;
            c = good(seqno++, now - (rs % 70) * CPS / 1000u);                 /* up to 70 ms old: some stale, some not */
            if ((rs >> 8) % 3 == 0) c.vel_req = (uint16_t)((rs >> 12) % 1300);
            if ((rs >> 9) % 3 == 0) c.acc_req = (uint16_t)((rs >> 13) % 7000);
            if ((rs >> 10) % 4 == 0) c.target_urad[0] = (int32_t)((rs >> 6) % 5000000) - 1500000;
            if ((rs >> 11) % 5 == 0) c.seq = rs % 3;
            env_encode(&c, b);
            r = door(&e2, &l2, b, ENV_CMD_LEN, now, 1, &k);
            if (r == ENV_OK) n_ok++;
        }
        CHECK(n_ok > 100, "the fuzz applied a good share of the mutated commands (so the next check means something)");
    }
#if defined(ENVELOPE_MUTANT_NO_SEQ_CHECK) || defined(ENVELOPE_MUTANT_NO_STALE_CHECK)
    CHECK(violations > 0, "mutant: the fuzz's sequence-zero and repeated requests were applied, and the link counted them");
#else
    CHECK(violations == 0, "no command the real envelope applied was called invalid by the classifier");
#endif

    /* the link on a sequence-zero request, seen by the envelope exactly as the door sees it */
    {
        envelope_t e3;
        uint32_t l3 = 0;
        int before = violations;
        env_reason r;
        envelope_init(&e3, &cfg, now, 1);
        c = good(0, now); env_encode(&c, b);
        r = door(&e3, &l3, b, ENV_CMD_LEN, now, 1, &k);
#ifdef ENVELOPE_MUTANT_NO_SEQ_CHECK
        CHECK(r == ENV_OK, "mutant: the envelope without a sequence check applies sequence zero");
        CHECK(k == KC_CL_SEQ && violations == before + 1, "mutant: the classifier called the applied request invalid, and the link counted it");
#else
        CHECK(r == ENV_SEQ, "the envelope refuses sequence zero");
        CHECK(k == KC_CL_SEQ && violations == before, "the classifier agrees and nothing was applied");
#endif
    }
    /* the link on a 75 ms old UNTAGGED request (Q6 item 3): the classifier uses the exact 50 ms limit, so a door with no staleness check is caught */
    {
        envelope_t e4;
        uint32_t l4 = 0;
        int before = violations;
        env_reason r;
        envelope_init(&e4, &cfg, now, 1);
        c = good(1, now - CPS * 75 / 1000); env_encode(&c, b);
        r = door(&e4, &l4, b, ENV_CMD_LEN, now, 1, &k);
#ifdef ENVELOPE_MUTANT_NO_STALE_CHECK
        CHECK(r == ENV_OK, "stale mutant: the envelope without a staleness check applies a 75 ms old command");
        CHECK(k == KC_CL_STALE && violations == before + 1, "stale mutant: the classifier called the applied request invalid, and the link counted it");
#else
        CHECK(r == ENV_STALE, "the envelope refuses a 75 ms old command");
        CHECK(k == KC_CL_STALE && violations == before, "the classifier agrees and nothing was applied");
#endif
    }
    printf("T13: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
