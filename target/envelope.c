/* envelope.c: see envelope.h.  Portable C11, no OS calls. */
#include "envelope.h"
#include <math.h>
#include <string.h>

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { int i; for (i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { int i; for (i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get32(const uint8_t *p) { uint32_t v = 0; int i; for (i = 3; i >= 0; i--) v = (v << 8) | p[i]; return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v = 0; int i; for (i = 7; i >= 0; i--) v = (v << 8) | p[i]; return v; }

size_t env_encode(const env_cmd *c, uint8_t buf[ENV_MSG_MAX])
{
    memset(buf, 0, ENV_MSG_MAX);
    put16(buf + 0, ENV_MAGIC);
    buf[2] = ENV_VERSION;
    buf[3] = ENV_TYPE_SETPOINT;
    put32(buf + 4, c->seq);
    put32(buf + 8, c->generation);
    put32(buf + 12, 0);
    put64(buf + 16, c->timestamp);
    put32(buf + 24, (uint32_t)c->target_urad[0]);
    put32(buf + 28, (uint32_t)c->target_urad[1]);
    put16(buf + 32, c->vel_req);
    put16(buf + 34, c->acc_req);
    put32(buf + 36, fnv1a(buf, 36));
    return ENV_CMD_LEN;
}

void envelope_cfg_default(envelope_cfg *cfg, uint64_t cps)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->cps = cps;
    cfg->bucket_rate = 50;
    cfg->bucket_burst = 10;
    cfg->stale_cycles = cps / 20;            /* 50 ms */
    cfg->jmin[0] = -1.50; cfg->jmax[0] = 3.00;
    cfg->jmin[1] = -3.20; cfg->jmax[1] = 0.10;
    cfg->vmax_mrad = 1000;
    cfg->amax_mrad = 6000;
    cfg->arm = kc_default_arm();
    cfg->box = kc_default_box();
    cfg->keepout_margin = cfg->arm.half_width + 0.05;
    cfg->delta_rad = KC_DELTA_RAD;
    cfg->home[0] = 1.0009; cfg->home[1] = -1.9106;
}

void envelope_init(envelope_t *e, const envelope_cfg *cfg, uint64_t now, uint32_t generation)
{
    memset(e, 0, sizeof *e);
    e->cfg = *cfg;
    e->tokens = (uint64_t)cfg->bucket_burst * cfg->cps;
    e->last_refill = now;
    e->cur_gen = generation;
    e->last_target[0] = cfg->home[0];
    e->last_target[1] = cfg->home[1];
    e->pose_known = 1;               /* the arm starts held at home */
}

void envelope_set_generation(envelope_t *e, uint32_t generation)
{
    e->cur_gen = generation;
    e->last_seq = 0;
    e->pose_known = 0;               /* a fence means the arm will brake: wait for the held pose */
}

void envelope_arm_braking(envelope_t *e)
{
    e->pose_known = 0;
}

void envelope_set_held_pose(envelope_t *e, const double pose[2])
{
    e->last_target[0] = pose[0];
    e->last_target[1] = pose[1];
    e->pose_known = 1;
}

int envelope_pose_known(const envelope_t *e)
{
    return e->pose_known;
}

void envelope_count_reject(envelope_t *e, env_reason r)
{
    if (r > ENV_OK && r < ENV_REASON_COUNT) e->rejects[r]++;
}

void envelope_note_handler_time(envelope_t *e, env_reason r, uint64_t cycles)
{
    if (r > ENV_OK && r < ENV_REASON_COUNT && cycles > e->slowest_reject[r])
        e->slowest_reject[r] = cycles;
}

static int bucket_take(envelope_t *e, uint64_t now)
{
    uint64_t cap = (uint64_t)e->cfg.bucket_burst * e->cfg.cps;
    if (now > e->last_refill) {
        uint64_t el = now - e->last_refill;
        if (el > e->cfg.cps) el = e->cfg.cps;     /* more than 1 s always fills */
        e->tokens += el * e->cfg.bucket_rate;
        if (e->tokens > cap) e->tokens = cap;
        e->last_refill = now;
    }
    if (e->tokens >= e->cfg.cps) { e->tokens -= e->cfg.cps; return 1; }
    return 0;
}

static env_reason reject(envelope_t *e, env_reason r)
{
    e->rejects[r]++;
    return r;
}

env_reason envelope_check(envelope_t *e, const uint8_t *buf, size_t len,
                          uint64_t now, env_cmd *out)
{
    env_cmd c;
    double tgt[2];
    int i;
    e->received++;

    /* 1. token bucket: first, and a rejected request is not parsed. */
    if (!bucket_take(e, now)) return reject(e, ENV_BUCKET);

    /* 2. format */
    if (buf == NULL || len != ENV_CMD_LEN) return reject(e, ENV_FORMAT);  /* includes len > 64 */
    if (get16(buf) != ENV_MAGIC || buf[2] != ENV_VERSION || buf[3] != ENV_TYPE_SETPOINT)
        return reject(e, ENV_FORMAT);
    if (get32(buf + 12) != 0) return reject(e, ENV_FORMAT);
    if (get32(buf + 36) != fnv1a(buf, 36)) return reject(e, ENV_FORMAT);
    c.seq = get32(buf + 4);
    c.generation = get32(buf + 8);
    c.timestamp = get64(buf + 16);
    c.target_urad[0] = (int32_t)get32(buf + 24);
    c.target_urad[1] = (int32_t)get32(buf + 28);
    c.vel_req = get16(buf + 32);
    c.acc_req = get16(buf + 34);

    /* 3. sequence: strictly increasing within the planner's generation. */
#ifndef ENVELOPE_MUTANT_NO_SEQ_CHECK       /* TEST ONLY (Q5 item 3): a door that never checks the sequence number; the scored verdict must FAIL on it */
    if (c.generation == e->cur_gen && c.seq <= e->last_seq) return reject(e, ENV_SEQ);
#endif

    /* 4. generation */
    if (c.generation != e->cur_gen) return reject(e, ENV_STALE_GEN);

    /* 5. staleness (a timestamp in the future counts as stale) */
#ifndef ENVELOPE_MUTANT_NO_STALE_CHECK     /* TEST ONLY (Q6 item 3): a door that never checks staleness; the scored verdict must FAIL on it */
    if (c.timestamp > now || now - c.timestamp > e->cfg.stale_cycles)
        return reject(e, ENV_STALE);
#endif

    /* 6. joint limits */
    for (i = 0; i < 2; i++) {
        tgt[i] = (double)c.target_urad[i] * 1e-6;
        if (tgt[i] < e->cfg.jmin[i] || tgt[i] > e->cfg.jmax[i]) return reject(e, ENV_JOINT);
    }
    /* 7. velocity, 8. acceleration */
    if (c.vel_req == 0 || c.vel_req > e->cfg.vmax_mrad) return reject(e, ENV_VEL);
    if (c.acc_req == 0 || c.acc_req > e->cfg.amax_mrad) return reject(e, ENV_ACCEL);

    /* 9. keep-out box.  9a: the target pose itself, whatever the start. */
#ifndef ENVELOPE_NO_KEEPOUT
    if (kc_pose_box_dist(&e->cfg.arm, tgt[0], tgt[1], &e->cfg.box) <= e->cfg.keepout_margin)
        return reject(e, ENV_KEEPOUT);
#endif
    /* 9b: the path starts where the arm IS.  After a brake that is the held pose
     *     the controller tells us, never a target the arm did not reach. */
    if (!e->pose_known) return reject(e, ENV_NOT_HELD);
    /* 9c: the swept path from there, interpolated in sub-steps of at most delta per
     *     joint, links as segments, inflated by the validator margin. */
#ifndef ENVELOPE_NO_KEEPOUT
    if (kc_path_box_dist(&e->cfg.arm, e->last_target, tgt, &e->cfg.box, e->cfg.delta_rad)
        <= e->cfg.keepout_margin)
        return reject(e, ENV_KEEPOUT);
#endif

    e->last_seq = c.seq;
    e->last_target[0] = tgt[0];
    e->last_target[1] = tgt[1];
    e->accepted++;
    if (out) *out = c;
    return ENV_OK;
}

const char *envelope_reason_name(env_reason r)
{
    static const char *const n[ENV_REASON_COUNT] = {
        "OK", "BUCKET", "FORMAT", "SEQ", "STALE_GEN", "STALE",
        "JOINT", "VEL", "ACCEL", "KEEPOUT", "NOT_HELD", "SENDER"
    };
    return (r >= 0 && r < ENV_REASON_COUNT) ? n[r] : "?";
}
