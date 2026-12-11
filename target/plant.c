/* plant.c: see plant.h.  Portable C11. */
#include "plant.h"
#include <math.h>
#include <string.h>

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static double inf_norm2(const double v[2])
{
    double a = fabs(v[0]), b = fabs(v[1]);
    return a > b ? a : b;
}

void plant_init(plant_t *p, const double th0[2])
{
    memset(p, 0, sizeof *p);
    p->th[0] = th0[0];
    p->th[1] = th0[1];
    p->hold[0] = th0[0];
    p->hold[1] = th0[1];
    p->mode = PLANT_HOLD;
    p->settle_cnt = PLANT_SETTLE_N;
}

static void limit_out(plant_t *p, plant_out *o)
{
    int i;
    for (i = 0; i < 2; i++) {
        double c = clampd(o->out[i], -PLANT_A_MAX, PLANT_A_MAX);
        if (c != o->out[i]) { o->clamped = 1; o->out[i] = c; }
    }
    if (o->clamped) p->clamp_count++;
}

/* Coordinated deceleration: scale so the larger joint decelerates at exactly
 * A_MAX (never more) and both joints stop together. */
static void brake_law(const plant_t *p, double dt, double out[2])
{
    double m = inf_norm2(p->om);
    if (m <= 1e-12) { out[0] = out[1] = 0.0; return; }
    if (m <= PLANT_A_MAX * dt) {
        out[0] = -p->om[0] / dt;
        out[1] = -p->om[1] / dt;
    } else {
        double k = PLANT_A_MAX / m;
        out[0] = -p->om[0] * k;
        out[1] = -p->om[1] * k;
    }
}

static void latch_target(plant_t *p, const plant_sp *sp)
{
    double d[2], n;
    p->latched[0] = sp->target[0];
    p->latched[1] = sp->target[1];
    p->have_latch = 1;
    d[0] = sp->target[0] - p->ref[0];
    d[1] = sp->target[1] - p->ref[1];
    n = inf_norm2(d);
    if (n < 1e-12) { p->dir[0] = p->dir[1] = 0.0; }
    else { p->dir[0] = d[0] / n; p->dir[1] = d[1] / n; }
}

static void ref_step(plant_t *p, const plant_sp *sp, double dt)
{
    double aref, vc, rem[2], d, vstop, st, step;
    aref = PLANT_REF_ACC_FRAC * clampd(sp->acc, 0.0, PLANT_A_MAX);
    vc = clampd(sp->vel, 0.0, PLANT_V_MAX);
    rem[0] = sp->target[0] - p->ref[0];
    rem[1] = sp->target[1] - p->ref[1];
    d = inf_norm2(rem);
    if (d < 1e-9 || aref <= 0.0) {
        p->ref[0] = sp->target[0]; p->ref[1] = sp->target[1];
        p->s = 0.0;
        return;
    }
    vstop = sqrt(2.0 * aref * d);
    st = vc < vstop ? vc : vstop;
    p->s += aref * dt;
    if (p->s > st) p->s = st;
    step = p->s * dt;
    if (step >= d) {
        p->ref[0] = sp->target[0]; p->ref[1] = sp->target[1];
        p->s = 0.0;
    } else {
        p->ref[0] += p->dir[0] * step;
        p->ref[1] += p->dir[1] * step;
    }
}

void plant_control(plant_t *p, const plant_sp *sp, double dt, plant_out *o)
{
    int i, entered_hold = 0;
    memset(o, 0, sizeof *o);

    /* Settled bookkeeping from the state at this commit. */
    if (fabs(p->om[0]) < PLANT_SETTLE_W && fabs(p->om[1]) < PLANT_SETTLE_W)
        p->settle_cnt++;
    else
        p->settle_cnt = 0;

    if (p->mode == PLANT_RUN && sp == NULL) {
        p->mode = PLANT_BRAKE;
        p->have_latch = 0;
        p->src_gen = 0;
        p->settle_cnt = (fabs(p->om[0]) < PLANT_SETTLE_W && fabs(p->om[1]) < PLANT_SETTLE_W) ? 1 : 0;
    }
    if (p->mode == PLANT_BRAKE && p->settle_cnt >= PLANT_SETTLE_N) {
        p->mode = PLANT_HOLD;
        p->hold[0] = p->th[0];
        p->hold[1] = p->th[1];
        entered_hold = 1;    /* this commit is HOLD; a setpoint is taken from the next one */
    }
    if (p->mode == PLANT_HOLD && sp != NULL && !entered_hold) {
        /* A valid, current-generation setpoint is applied only from HOLD,
         * that is, only after the arm is settled. */
        p->mode = PLANT_RUN;
        p->ref[0] = p->th[0]; p->ref[1] = p->th[1];
        p->s = 0.0;
        p->have_latch = 0;
    }

    switch (p->mode) {
    case PLANT_RUN: {
        double vr[2];
        if (!p->have_latch ||
            fabs(p->latched[0] - sp->target[0]) > 1e-9 ||
            fabs(p->latched[1] - sp->target[1]) > 1e-9)
            latch_target(p, sp);
        p->src_gen = sp->gen;
        ref_step(p, sp, dt);
        vr[0] = p->dir[0] * p->s;
        vr[1] = p->dir[1] * p->s;
        for (i = 0; i < 2; i++)
            o->out[i] = PLANT_KP * (p->ref[i] - p->th[i]) + PLANT_KD * (vr[i] - p->om[i]);
        o->src_gen = p->src_gen;
        break;
    }
    case PLANT_BRAKE:
        brake_law(p, dt, o->out);
        o->src_gen = 0;
        break;
    case PLANT_HOLD:
    default:
        for (i = 0; i < 2; i++)
            o->out[i] = PLANT_KP * (p->hold[i] - p->th[i]) - PLANT_KD * p->om[i];
        o->src_gen = 0;
        break;
    }
    o->mode = p->mode;
    limit_out(p, o);
}

void plant_integrate(plant_t *p, const plant_out *o, double dt)
{
    int i;
    for (i = 0; i < 2; i++) {
        double w = p->om[i] + o->out[i] * dt;
        double wc = clampd(w, -PLANT_V_MAX, PLANT_V_MAX);
        p->th[i] += p->om[i] * dt + 0.5 * o->out[i] * dt * dt;
        p->om[i] = wc;
    }
}
