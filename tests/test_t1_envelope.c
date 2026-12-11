/* T1: envelope_check() for every reject reason and the interpolated keep-out
 * geometry (SPEC section 13).  Host build, no QNX.  Exit 0 = all green. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "envelope.h"
#include "geometry.h"
#include "ingress.h"

#define CPS 1000000000ull
#define MS (CPS / 1000ull)

static int g_fail, g_checks;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { g_fail++; printf("  FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

static envelope_cfg cfg;
static uint64_t now;

static const double HOME[2] = { 1.0009, -1.9106 };
static const double APP[2] = { 0.5242, -1.3486 };      /* approach pose: tip (0.55, -0.02) */

static void fresh(envelope_t *e)
{
    envelope_cfg_default(&cfg, CPS);
    now = 10 * CPS;
    envelope_init(e, &cfg, now, 1);
}

static env_cmd cmd(uint32_t seq, const double th[2])
{
    env_cmd c;
    memset(&c, 0, sizeof c);
    c.seq = seq; c.generation = 1; c.timestamp = now - 1 * MS;
    c.target_urad[0] = (int32_t)llround(th[0] * 1e6);
    c.target_urad[1] = (int32_t)llround(th[1] * 1e6);
    c.vel_req = 800; c.acc_req = 6000;
    return c;
}

static env_reason send(envelope_t *e, const env_cmd *c)
{
    uint8_t b[ENV_MSG_MAX];
    size_t n = env_encode(c, b);
    return envelope_check(e, b, n, now, NULL);
}

static env_reason send_raw(envelope_t *e, uint8_t *b, size_t n)
{
    return envelope_check(e, b, n, now, NULL);
}

/* a client message that records how much of it the adapter asked for */
typedef struct { const uint8_t *p; size_t n; size_t max_want, calls; } probe_t;
static size_t probe_read(void *ctx, uint8_t *dst, size_t want)
{
    probe_t *pr = (probe_t *)ctx;
    size_t k = want < pr->n ? want : pr->n;
    pr->calls++;
    if (want > pr->max_want) pr->max_want = want;
    if (k) memcpy(dst, pr->p, k);
    return k;
}
/* a broken read callback: reports more bytes than it was asked for */
static size_t over_read(void *ctx, uint8_t *dst, size_t want)
{
    memcpy(dst, ctx, want);
    return want + 1;
}

int main(void)
{
    envelope_t e;
    env_cmd c;
    uint8_t b[ENV_MSG_MAX + 8];
    size_t n;
    int i;

    printf("T1 (host): envelope_check, geometry\n");

    /* ---- valid command, then every reject reason ---- */
    fresh(&e);
    c = cmd(1, APP);
    CHECK(send(&e, &c) == ENV_OK, "valid command accepted");
    CHECK(e.accepted == 1, "accepted counted");

    /* BUCKET: burst of 10 at one instant, the 11th is rejected, and an
     * over-budget request is NOT parsed (garbage gives BUCKET, not FORMAT). */
    fresh(&e);
    for (i = 0; i < 10; i++) {
        double t[2] = { APP[0], APP[1] };
        c = cmd((uint32_t)(i + 1), t);
        CHECK(send(&e, &c) == ENV_OK, "burst request accepted");
    }
    c = cmd(11, APP);
    CHECK(send(&e, &c) == ENV_BUCKET, "11th request in one instant is BUCKET");
    memset(b, 0xAA, sizeof b);
    CHECK(send_raw(&e, b, 17) == ENV_BUCKET, "garbage past the bucket is BUCKET (not parsed)");
    CHECK(e.rejects[ENV_FORMAT] == 0, "no FORMAT counted while the bucket is empty");
    now += 19 * MS;                                      /* 0.95 token */
    c = cmd(11, APP);
    CHECK(send(&e, &c) == ENV_BUCKET, "19 ms later still no token (50 per second)");
    now += 1 * MS;                                       /* 1 token */
    c = cmd(11, APP);
    CHECK(send(&e, &c) == ENV_OK, "20 ms later one token");
    now += 5 * CPS;                                      /* long idle: burst cap is 10, not more */
    for (i = 0; i < 10; i++) { c = cmd((uint32_t)(12 + i), APP); CHECK(send(&e, &c) == ENV_OK, "after idle: 10 pass"); }
    c = cmd(22, APP);
    CHECK(send(&e, &c) == ENV_BUCKET, "after idle: the 11th is BUCKET (burst cap 10)");

    /* FORMAT */
    fresh(&e);
    c = cmd(1, APP); n = env_encode(&c, b);
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    b[0] ^= 1;                                CHECK(send_raw(&e, b, n) == ENV_FORMAT, "bad magic"); b[0] ^= 1;
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    b[2] = 9;                                 CHECK(send_raw(&e, b, n) == ENV_FORMAT, "bad version");
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    b[3] = 7;                                 CHECK(send_raw(&e, b, n) == ENV_FORMAT, "bad type");
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    b[12] = 1;                                CHECK(send_raw(&e, b, n) == ENV_FORMAT, "reserved word not zero");
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    b[25] ^= 0x40;                            CHECK(send_raw(&e, b, n) == ENV_FORMAT, "checksum mismatch");
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    CHECK(send_raw(&e, b, n - 1) == ENV_FORMAT, "short by one byte");
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    CHECK(send_raw(&e, b, n + 1) == ENV_FORMAT, "long by one byte");
    now += 25 * MS; c = cmd(1, APP); n = env_encode(&c, b);
    CHECK(send_raw(&e, b, ENV_MSG_MAX + 1) == ENV_FORMAT, "over the 64-byte cap");
    now += 25 * MS;
    CHECK(envelope_check(&e, NULL, 0, now, NULL) == ENV_FORMAT, "empty request");
    CHECK(e.accepted == 0, "nothing was accepted by the malformed requests");

    /* SEQ */
    fresh(&e);
    c = cmd(5, APP); CHECK(send(&e, &c) == ENV_OK, "seq 5 accepted");
    now += 25 * MS; c = cmd(5, APP); CHECK(send(&e, &c) == ENV_SEQ, "same seq is SEQ");
    now += 25 * MS; c = cmd(4, APP); CHECK(send(&e, &c) == ENV_SEQ, "lower seq is SEQ");
    now += 25 * MS; c = cmd(0, APP); CHECK(send(&e, &c) == ENV_SEQ, "seq 0 is SEQ");
    now += 25 * MS; c = cmd(9, APP); CHECK(send(&e, &c) == ENV_OK, "a gap in seq is allowed");

    /* STALE_GEN */
    fresh(&e);
    c = cmd(1, APP); c.generation = 2;
    CHECK(send(&e, &c) == ENV_STALE_GEN, "future generation is STALE_GEN");
    now += 25 * MS;
    envelope_set_generation(&e, 2);
    c = cmd(1, APP); c.generation = 1;
    CHECK(send(&e, &c) == ENV_STALE_GEN, "old generation after the fence is STALE_GEN");
    now += 25 * MS;
    c = cmd(1, APP); c.generation = 2;
    CHECK(send(&e, &c) == ENV_NOT_HELD, "after a fence the held pose is unknown: a path cannot be judged (NOT_HELD)");
    now += 25 * MS;
    envelope_set_held_pose(&e, HOME);
    c = cmd(1, APP); c.generation = 2;
    CHECK(send(&e, &c) == ENV_OK, "new generation restarts its sequence at 1 (a NOT_HELD reject did not consume it)");

    /* STALE */
    fresh(&e);
    c = cmd(1, APP); c.timestamp = now - 51 * MS;
    CHECK(send(&e, &c) == ENV_STALE, "51 ms old is STALE");
    now += 25 * MS;
    c = cmd(1, APP); c.timestamp = now - 50 * MS;
    CHECK(send(&e, &c) == ENV_OK, "exactly 50 ms old is accepted");
    now += 25 * MS;
    c = cmd(2, APP); c.timestamp = now + 1 * MS;
    CHECK(send(&e, &c) == ENV_STALE, "a timestamp in the future is STALE");

    /* JOINT: each of the four limits */
    {
        const double lim[4][2] = { { 3.05, -1.0 }, { -1.55, -1.0 }, { 1.0, 0.2 }, { 1.0, -3.3 } };
        for (i = 0; i < 4; i++) {
            fresh(&e);
            c = cmd(1, lim[i]);
            CHECK(send(&e, &c) == ENV_JOINT, "joint limit violated");
        }
    }
    /* VEL and ACCEL */
    fresh(&e);
    c = cmd(1, APP); c.vel_req = 1001; CHECK(send(&e, &c) == ENV_VEL, "vel above 1.0 rad/s");
    now += 25 * MS; c = cmd(1, APP); c.vel_req = 0; CHECK(send(&e, &c) == ENV_VEL, "vel zero");
    now += 25 * MS; c = cmd(1, APP); c.vel_req = 1000; CHECK(send(&e, &c) == ENV_OK, "vel exactly 1.0 accepted");
    now += 25 * MS; c = cmd(2, APP); c.acc_req = 6001; CHECK(send(&e, &c) == ENV_ACCEL, "acc above 6 rad/s^2");
    now += 25 * MS; c = cmd(2, APP); c.acc_req = 0; CHECK(send(&e, &c) == ENV_ACCEL, "acc zero");

    /* ---- keep-out: end point inside, and the link-2 sweep case ---- */
    {
        const double inbox[2] = { -1.059, -2.246 };      /* tip (-0.10, -0.30), inside the box */
        kc_arm arm = kc_default_arm();
        kc_box box = kc_default_box();
        kc_vec2 el, tip;
        fresh(&e);
        kc_fk(&arm, inbox[0], inbox[1], &el, &tip);
        CHECK(tip.x > box.x0 && tip.x < box.x1 && tip.y > box.y0 && tip.y < box.y1, "test pose has its tip in the box");
        c = cmd(1, inbox);
        CHECK(send(&e, &c) == ENV_KEEPOUT, "target inside the box is KEEPOUT");
        CHECK(e.last_target[0] == HOME[0], "a KEEPOUT reject does not move the last accepted target");
    }
    {
        /* Both end poses are clear of the box by more than the validator margin,
         * link 1 never moves (same theta1), but link 2 sweeps through the box. */
        double a[2] = { -0.80, -3.10 }, bb[2] = { -0.80, -1.40 };
        kc_arm arm = kc_default_arm();
        kc_box box = kc_default_box();
        double da, db, fine, coarse, link1 = 1e9;
        long s;
        fresh(&e);
        da = kc_pose_box_dist(&arm, a[0], a[1], &box);
        db = kc_pose_box_dist(&arm, bb[0], bb[1], &box);
        CHECK(da > cfg.keepout_margin && db > cfg.keepout_margin, "sweep case: both end poses clear of the box and its margin");
        fine = kc_path_box_dist(&arm, a, bb, &box, KC_DELTA_RAD);
        coarse = kc_path_box_dist(&arm, a, bb, &box, 10.0);    /* one step: end points only */
        CHECK(coarse > cfg.keepout_margin, "sweep case: an end-point-only test would pass it");
        CHECK(fine <= 0.0, "sweep case: the 0.1 degree interpolation finds link 2 inside the box");
        for (s = 0; s <= 2000; s++) {
            double f = (double)s / 2000.0, t2 = a[1] + (bb[1] - a[1]) * f;
            kc_vec2 el2, tp2, org = { 0.0, 0.0 };
            double d;
            kc_fk(&arm, a[0], t2, &el2, &tp2);
            d = kc_seg_box_dist(org, el2, &box);
            if (d < link1) link1 = d;
        }
        CHECK(link1 > cfg.keepout_margin, "sweep case: link 1 never comes near the box, only link 2 sweeps it");
        e.last_target[0] = a[0]; e.last_target[1] = a[1];     /* white-box: arm accepted at pose a */
        c = cmd(1, bb);
        CHECK(send(&e, &c) == ENV_KEEPOUT, "link-2 sweep case is KEEPOUT through envelope_check");
        /* and the same move in the opposite direction */
        e.last_target[0] = bb[0]; e.last_target[1] = bb[1];
        now += 25 * MS; c = cmd(2, a);
        CHECK(send(&e, &c) == ENV_KEEPOUT, "reverse sweep is KEEPOUT");
        /* a clear move of the same kind is accepted */
        e.last_target[0] = -0.80; e.last_target[1] = -3.10;
        now += 25 * MS; c = cmd(3, (double[2]){ -0.80, -3.00 });
        CHECK(send(&e, &c) == ENV_OK, "a short clear move of the same link is accepted");
    }
    /* nominal pick path is clear: home -> approach -> descent -> lift -> carry */
    {
        const double path[5][2] = { { 1.0009, -1.9106 }, { 0.5242, -1.3486 }, { 0.1439, -1.1751 },
                                    { 0.5242, -1.3486 }, { 0.7743, -2.2983 } };
        fresh(&e);
        for (i = 1; i < 5; i++) {
            now += 25 * MS;
            c = cmd((uint32_t)i, path[i]);
            CHECK(send(&e, &c) == ENV_OK, "nominal pick waypoint accepted");
        }
    }


    /* ---- swept admission after braking (R1 finding 9) ---- */
    {
        /* The arm braked to rest at H; the plan's last accepted target is B.  A command that
         * repeats B is a stationary sweep from B but a sweep through the box from H. */
        const double B[2] = { -0.80, -3.10 }, H[2] = { -0.80, -1.40 };
        const double inbox[2] = { -1.059, -2.246 };
        kc_arm arm = kc_default_arm();
        kc_box box = kc_default_box();
        envelope_t e2;
        fresh(&e2);
        CHECK(kc_path_box_dist(&arm, H, B, &box, KC_DELTA_RAD) <= cfg.keepout_margin, "swept case: the path from H to B crosses the box");
        CHECK(kc_path_box_dist(&arm, B, B, &box, KC_DELTA_RAD) > cfg.keepout_margin, "swept case: the path from B to B is clear");
        e2.last_target[0] = B[0]; e2.last_target[1] = B[1];     /* white box: B was the last accepted target */
        CHECK(envelope_pose_known(&e2), "pose is known while the arm follows the plan");
        envelope_arm_braking(&e2);
        CHECK(!envelope_pose_known(&e2), "braking: pose unknown");
        c = cmd(1, B);
        CHECK(send(&e2, &c) == ENV_NOT_HELD, "while braking, a path is not judged: NOT_HELD");
        CHECK(e2.rejects[ENV_NOT_HELD] == 1 && e2.accepted == 0 && e2.last_seq == 0, "NOT_HELD counted, nothing accepted, sequence not consumed");
        now += 25 * MS;
        envelope_set_held_pose(&e2, H);                         /* the controller reports where it holds */
        CHECK(envelope_pose_known(&e2), "held pose given: pose known");
        c = cmd(1, B);
        CHECK(send(&e2, &c) == ENV_KEEPOUT, "after braking, repeating the last target is swept from the HELD pose: KEEPOUT");
        now += 25 * MS;
        envelope_set_held_pose(&e2, B);                         /* held where the target is: stationary, clear */
        c = cmd(1, B);
        CHECK(send(&e2, &c) == ENV_OK, "held at the target: a repeat of it is accepted");
        /* a target inside the box is KEEPOUT whether or not the pose is known */
        fresh(&e2);
        envelope_arm_braking(&e2);
        c = cmd(1, inbox);
        CHECK(send(&e2, &c) == ENV_KEEPOUT, "target inside the box while braking: KEEPOUT (not NOT_HELD)");
        /* a fence clears the pose too */
        fresh(&e2);
        envelope_set_generation(&e2, 2);
        CHECK(!envelope_pose_known(&e2), "a fence clears the held pose");
    }

    /* ---- ingress adapter: bounded read, sender check, then the envelope (R1 finding 8) ---- */
    {
        envelope_t e3;
        ingress_t g;
        probe_t pr;
        uint8_t big[4096], good[ENV_MSG_MAX];
        size_t gn;
        uint64_t tok;
        env_cmd cc;
        const uint32_t PLANNER = 100, ROGUE = 666;
        fresh(&e3);
        ingress_init(&g, &e3, PLANNER);
        memset(big, 0x5A, sizeof big);

        cc = cmd(1, APP);
        gn = env_encode(&cc, good);
        CHECK(ingress_write_buf(&g, PLANNER, 1, good, gn, now, NULL) == ENV_OK, "ingress: the registered planner's valid command is accepted");

        /* a rogue sender with a perfectly valid command */
        now += 25 * MS;
        cc = cmd(2, APP); gn = env_encode(&cc, good);
        tok = e3.tokens;
        CHECK(ingress_write_buf(&g, ROGUE, 1, good, gn, now, NULL) == ENV_SENDER, "ingress: a valid command from a rogue pid is SENDER");
        CHECK(e3.rejects[ENV_SENDER] == 1 && e3.accepted == 1, "ingress: SENDER counted, nothing accepted");
        CHECK(e3.tokens == tok, "ingress: a rogue sender does not spend the planner's tokens");
        CHECK(e3.received == 2, "ingress: the rogue request still counts as received");
        CHECK(ingress_write_buf(&g, 0, 1, good, gn, now, NULL) == ENV_SENDER, "ingress: pid 0 is not the planner");
        CHECK(ingress_write_buf(&g, PLANNER, 1, good, gn, now, NULL) == ENV_OK, "ingress: the planner's command (same bytes) is accepted afterwards");

        /* the planner's pid with an old generation */
        now += 25 * MS;
        cc = cmd(3, APP); gn = env_encode(&cc, good);
        CHECK(ingress_write(&g, PLANNER, 2, NULL, NULL, 0, now, NULL) == ENV_STALE_GEN, "ingress: planner pid, wrong generation: STALE_GEN");
        CHECK(e3.rejects[ENV_STALE_GEN] == 1, "ingress: STALE_GEN counted");

        /* oversized write from the planner: at most 64 bytes asked for, FORMAT */
        now += 25 * MS;
        pr.p = big; pr.n = sizeof big; pr.max_want = 0; pr.calls = 0;
        CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, sizeof big, now, NULL) == ENV_FORMAT, "ingress: a 4096-byte write is FORMAT");
        CHECK(pr.max_want <= INGRESS_READ_CAP && pr.max_want == 64, "ingress: at most 64 bytes were read of a 4096-byte write");
        /* oversized write from a rogue sender: still bounded, and SENDER */
        pr.max_want = 0; pr.calls = 0;
        CHECK(ingress_write(&g, ROGUE, 1, probe_read, &pr, 100000, now, NULL) == ENV_SENDER, "ingress: oversized write from a rogue pid is SENDER");
        CHECK(pr.max_want <= INGRESS_READ_CAP, "ingress: at most 64 bytes were read of a 100000-byte write from a rogue pid");
        /* 65 and 64 bytes */
        now += 25 * MS;
        pr.max_want = 0;
        CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, 65, now, NULL) == ENV_FORMAT && pr.max_want <= 64, "ingress: 65 bytes is FORMAT, 64 read at most");
        now += 25 * MS;
        pr.max_want = 0;
        CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, 64, now, NULL) == ENV_FORMAT && pr.max_want == 64, "ingress: 64 bytes is FORMAT (a command is 40)");
        /* exactly a command, through the callback path */
        now += 25 * MS;
        cc = cmd(4, APP); gn = env_encode(&cc, good);
        pr.p = good; pr.n = gn; pr.max_want = 0;
        CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, gn, now, NULL) == ENV_OK && pr.max_want == 40, "ingress: a 40-byte command is read as 40 bytes and accepted");
        /* zero length and a short read */
        now += 25 * MS;
        pr.calls = 0;
        CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, 0, now, NULL) == ENV_FORMAT && pr.calls == 0, "ingress: zero-length write is FORMAT and reads nothing");
        now += 25 * MS;
        pr.p = good; pr.n = 30; pr.max_want = 0;
        CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, 40, now, NULL) == ENV_FORMAT, "ingress: a client that delivers 30 of 40 declared bytes is FORMAT");
        /* R2 framing: the declared length and the bytes actually read must agree.  A client that
         * declares 41 bytes but delivers a valid 40-byte command must not be forwarded as the shorter
         * valid message. */
        {
            uint64_t acc0, rej0, rx0, tok0;
            (void)tok0;
            size_t decl;
            for (decl = 41; decl <= 64; decl += (decl == 41 ? 23 : 1)) {   /* 41 and 64 */
                now += 25 * MS;
                cc = cmd(10, APP); gn = env_encode(&cc, good);
                pr.p = good; pr.n = gn; pr.max_want = 0; pr.calls = 0;
                acc0 = e3.accepted; rej0 = e3.rejects[ENV_FORMAT]; rx0 = e3.received;
                CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, decl, now, NULL) == ENV_FORMAT,
                      "ingress: declared 41 or 64 bytes with a valid 40-byte command delivered is FORMAT, not OK");
                CHECK(e3.accepted == acc0 && e3.rejects[ENV_FORMAT] == rej0 + 1 && e3.received == rx0 + 1,
                      "ingress: the framing error is one received request, one FORMAT, nothing accepted");
                CHECK(pr.max_want <= INGRESS_READ_CAP, "ingress: the framing case read at most 64 bytes");
            }
            /* the same command is accepted once the framing is right (the sequence was not consumed) */
            now += 25 * MS;
            pr.p = good; pr.n = gn; pr.max_want = 0;
            CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, gn, now, NULL) == ENV_OK, "ingress: the same command, correctly framed, is accepted afterwards");
            /* declared 40, delivered 39, 20 and 0: FORMAT, and the bytes past the delivered ones are never parsed */
            {
                size_t got;
                static const size_t gots[3] = { 39, 20, 0 };
                int ii;
                for (ii = 0; ii < 3; ii++) {
                    got = gots[ii];
                    now += 25 * MS;
                    cc = cmd(11 + (uint32_t)ii, APP); gn = env_encode(&cc, good);
                    pr.p = good; pr.n = got; pr.max_want = 0;
                    acc0 = e3.accepted;
                    CHECK(ingress_write(&g, PLANNER, 1, probe_read, &pr, 40, now, NULL) == ENV_FORMAT && e3.accepted == acc0,
                          "ingress: 40 declared, fewer delivered: FORMAT, nothing accepted");
                }
            }
            /* a read callback that claims more bytes than it was asked for is a framing error too */
            now += 25 * MS;
            cc = cmd(20, APP); gn = env_encode(&cc, good);
            acc0 = e3.accepted;
            CHECK(ingress_write(&g, PLANNER, 1, over_read, good, 40, now, NULL) == ENV_FORMAT && e3.accepted == acc0,
                  "ingress: a read that returns more than was asked for is FORMAT");
            /* a rogue sender with a framing error is still SENDER (sender first, no token spent) */
            now += 25 * MS;
            pr.p = good; pr.n = gn; pr.max_want = 0;
            tok0 = e3.tokens;
            CHECK(ingress_write(&g, ROGUE, 1, probe_read, &pr, 41, now, NULL) == ENV_SENDER && e3.tokens == tok0,
                  "ingress: a rogue sender with a framing error is SENDER and spends no token");
        }
        /* a respawned planner has a new pid */
        now += 25 * MS;
        ingress_set_planner(&g, 101);
        cc = cmd(30, APP); gn = env_encode(&cc, good);
        CHECK(ingress_write_buf(&g, PLANNER, 1, good, gn, now, NULL) == ENV_SENDER, "ingress: the old planner pid is a rogue once the supervisor registers a new one");
        CHECK(ingress_write_buf(&g, 101, 1, good, gn, now, NULL) == ENV_OK, "ingress: the new planner pid is accepted");
    }

    /* ---- SENDER is counted by the ingress adapter; it lives in the same table ---- */
    fresh(&e);
    envelope_count_reject(&e, ENV_SENDER);
    envelope_note_handler_time(&e, ENV_SENDER, 1234);
    CHECK(e.rejects[ENV_SENDER] == 1 && e.slowest_reject[ENV_SENDER] == 1234, "SENDER counted, slowest reject noted");

    /* ---- margin m of SPEC section 7 ---- */
    {
        kc_arm arm = kc_default_arm();
        double dt = 0.005, d = KC_DELTA_RAD, e1 = d / 2 + 6.0 * dt * dt / 8.0;
        double want = arm.half_width + (arm.l1 + arm.l2) * e1 + arm.l2 * e1;
        CHECK(fabs(kc_margin_m(&arm, d, 6.0, dt) - want) < 1e-12, "margin m matches the section 7 formula");
        CHECK(kc_margin_m(&arm, d, 6.0, 0.010) > kc_margin_m(&arm, d, 6.0, 0.005), "margin grows with the measured interval");
    }
    /* ---- segment / box distance spot checks ---- */
    {
        kc_box box = { 0, 0, 1, 1 };
        kc_vec2 a1 = { -1, 0.5 }, b1 = { 2, 0.5 };      /* crosses */
        kc_vec2 a2 = { 2, 2 }, b2 = { 3, 2 };           /* corner distance sqrt(2) */
        kc_vec2 a3 = { -1, 2 }, b3 = { 2, -1 };         /* diagonal cutting the corner region: crosses */
        kc_vec2 a4 = { 1.5, -1 }, b4 = { 1.5, 2 };      /* parallel, 0.5 away */
        CHECK(kc_seg_box_dist(a1, b1, &box) == 0.0, "crossing segment: distance 0");
        CHECK(fabs(kc_seg_box_dist(a2, b2, &box) - sqrt(2.0)) < 1e-12, "corner distance");
        CHECK(kc_seg_box_dist(a3, b3, &box) == 0.0, "diagonal crossing");
        CHECK(fabs(kc_seg_box_dist(a4, b4, &box) - 0.5) < 1e-12, "parallel distance");
    }

    /* every reason except OK has been counted at least once across the run above is
     * checked reason by reason in the sections; report totals */
    printf("T1: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
