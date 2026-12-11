/* plant.h: simulated 2-link arm with a PD controller and the RUN / BRAKE /
 * HOLD mode machine (SPEC sections 1, 6, 7).  Portable C11, no OS calls;
 * time is passed in as a step length.  Gravity is ignored (the simulated arm
 * is gravity compensated).
 *
 * One controller step per release:
 *   plant_control()   decides mode and output (joint acceleration command)
 *                     from the CURRENT state; this is what the ring records,
 *                     together with the state it was computed from;
 *   plant_integrate() then advances the plant one period under that output.
 *
 * Braking never exceeds A_MAX: BRAKE is a coordinated deceleration (both joints
 * reach rest together, so the path stays on the line they were travelling).
 */
#ifndef KC_PLANT_H
#define KC_PLANT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLANT_A_MAX 6.0        /* rad/s^2 (proposed, SPEC section 7) */
#define PLANT_V_MAX 1.0        /* rad/s peak joint speed             */
#define PLANT_SETTLE_W 0.02    /* rad/s: "settled" speed threshold   */
#define PLANT_SETTLE_N 5       /* consecutive commits                 */
#define PLANT_KP 900.0         /* 1/s^2  */
#define PLANT_KD 60.0          /* 1/s    */
#define PLANT_REF_ACC_FRAC 0.5 /* reference accel = this * min(acc_req, A_MAX) */

typedef enum { PLANT_RUN = 0, PLANT_BRAKE = 1, PLANT_HOLD = 2 } plant_mode;

/* A setpoint as the controller sees it after the mailbox read. */
typedef struct {
    uint32_t gen;        /* generation of the planner that produced it */
    double target[2];    /* rad */
    double vel;          /* rad/s cruise limit requested */
    double acc;          /* rad/s^2 requested */
} plant_sp;

typedef struct {
    double th[2], om[2];       /* true plant state */
    plant_mode mode;
    int settle_cnt;
    double hold[2];
    /* reference generator (RUN) */
    double ref[2], dir[2], s;  /* s: speed of the reference along dir, rad/s */
    double latched[2];
    int have_latch;
    uint32_t src_gen;          /* generation of the setpoint driving RUN */
    uint64_t clamp_count;      /* outputs limited to +-A_MAX */
} plant_t;

typedef struct {
    double out[2];             /* commanded joint accelerations, rad/s^2 */
    plant_mode mode;
    uint32_t src_gen;          /* 0 when no setpoint produced this output */
    int clamped;
} plant_out;

void plant_init(plant_t *p, const double th0[2]);

/* sp == NULL means "no valid setpoint" (none, expired or old generation). */
void plant_control(plant_t *p, const plant_sp *sp, double dt, plant_out *o);

void plant_integrate(plant_t *p, const plant_out *o, double dt);

#ifdef __cplusplus
}
#endif
#endif
