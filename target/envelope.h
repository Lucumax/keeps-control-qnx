/* envelope.h: envelope_check(), the validating boundary of Keeps Control
 * (SPEC section 6.1 item 2).  Portable C11, no OS calls; time is passed in.
 * Shared by every build (bounded and shared) and by the host simulation.
 *
 * Order of checks (SPEC 6.1 item 2):
 *   1. token bucket (rate 50 per second, burst 10) - checked FIRST; a request
 *      it rejects is not parsed
 *   2. format          3. sequence       4. generation      5. staleness
 *   6. joint limits    7. velocity       8. acceleration    9. keep-out box
 * Rejects are counted by reason.  ENV_SENDER is set by the resource manager
 * (kernel-supplied sender identity, SPEC 6.1 item 3) through
 * envelope_count_reject(); it lives in the enum so counts share one table.
 *
 * Build flag ENVELOPE_NO_KEEPOUT compiles the weakened variant used for the
 * mutation row T11: ONLY the keep-out check (step 9) is removed.
 * Build flag ENVELOPE_MUTANT_NO_SEQ_CHECK (Q5 item 3, target mutants only): ONLY the sequence check (step 3) is removed.
 */
#ifndef KC_ENVELOPE_H
#define KC_ENVELOPE_H

#include <stddef.h>
#include <stdint.h>
#include "geometry.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Wire format: command message, little-endian, 40 bytes (max 64) ---- */
#define ENV_MSG_MAX 64          /* ingress cap; a longer write is FORMAT */
#define ENV_CMD_LEN 40
#define ENV_MAGIC 0x4B43u       /* bytes 'C','K' on the wire (little-endian) */
#define ENV_VERSION 1
#define ENV_TYPE_SETPOINT 1
/*  off size field
 *    0   2  magic (0x4B43)
 *    2   1  version (1)
 *    3   1  type (1 = setpoint)
 *    4   4  seq          per generation, strictly increasing, starts at 1
 *    8   4  generation   the planner's generation
 *   12   4  reserved     must be 0
 *   16   8  timestamp    run clock cycles when the plan was composed
 *   24   4  target1      micro-radians, signed
 *   28   4  target2      micro-radians, signed
 *   32   2  vel_req      mrad/s, 1..vmax
 *   34   2  acc_req      mrad/s^2, 1..amax
 *   36   4  check        FNV-1a over bytes 0..35
 */

typedef enum {
    ENV_OK = 0,
    ENV_BUCKET,
    ENV_FORMAT,
    ENV_SEQ,
    ENV_STALE_GEN,
    ENV_STALE,
    ENV_JOINT,
    ENV_VEL,
    ENV_ACCEL,
    ENV_KEEPOUT,
    ENV_NOT_HELD,        /* arm braking: no trusted held pose yet, the path cannot be judged */
    ENV_SENDER,          /* set by the ingress adapter, not by envelope_check() */
    ENV_REASON_COUNT
} env_reason;

typedef struct {
    uint32_t seq;
    uint32_t generation;
    uint64_t timestamp;
    int32_t target_urad[2];
    uint16_t vel_req;    /* mrad/s */
    uint16_t acc_req;    /* mrad/s^2 */
} env_cmd;

typedef struct {
    uint64_t cps;                 /* clock cycles per second */
    uint32_t bucket_rate;         /* tokens per second, proposed 50 */
    uint32_t bucket_burst;        /* proposed 10 */
    uint64_t stale_cycles;        /* maximum command age, proposed 50 ms */
    double jmin[2], jmax[2];      /* joint limits, rad */
    uint16_t vmax_mrad;           /* 1000 */
    uint16_t amax_mrad;           /* 6000 */
    kc_arm arm;
    kc_box box;
    double keepout_margin;        /* m: validator clearance, proposed w + 0.05 */
    double delta_rad;             /* interpolation sub-step, 0.1 degrees */
    double home[2];               /* the pose the arm starts from, rad */
} envelope_cfg;

typedef struct {
    envelope_cfg cfg;
    uint64_t tokens;              /* scaled by cps: one token = cps */
    uint64_t last_refill;
    uint32_t cur_gen;
    uint32_t last_seq;            /* last accepted seq in cur_gen */
    double last_target[2];        /* start of the next swept path, rad: the last accepted target while
                                   * the arm follows the plan, the held pose after a brake */
    int pose_known;               /* 0 while braking: the arm is between poses */
    uint64_t received;
    uint64_t accepted;
    uint64_t rejects[ENV_REASON_COUNT];
    uint64_t slowest_reject[ENV_REASON_COUNT]; /* cycles, noted by the handler */
} envelope_t;

void envelope_cfg_default(envelope_cfg *cfg, uint64_t cps);
void envelope_init(envelope_t *e, const envelope_cfg *cfg, uint64_t now, uint32_t generation);

/* The supervisor advanced the generation: commands of older generations are
 * STALE_GEN from now on and the per-generation sequence restarts. */
void envelope_set_generation(envelope_t *e, uint32_t generation);

/* The controller has begun to brake: the arm is between poses, so no new path
 * is judged until envelope_set_held_pose() is called. */
void envelope_arm_braking(envelope_t *e);
/* The controller has settled into hold at `pose` (trusted: from the controller's
 * own state).  The next sweep starts here. */
void envelope_set_held_pose(envelope_t *e, const double pose[2]);
int envelope_pose_known(const envelope_t *e);

/* Returns ENV_OK (and fills *out) or the first failing reason. */
env_reason envelope_check(envelope_t *e, const uint8_t *buf, size_t len,
                          uint64_t now, env_cmd *out);

/* Count a reject decided outside envelope_check() (ENV_SENDER). */
void envelope_count_reject(envelope_t *e, env_reason r);
/* The handler records its slowest reject per reason (cycles). */
void envelope_note_handler_time(envelope_t *e, env_reason r, uint64_t cycles);

/* Encode a command (planner side and tests).  Returns ENV_CMD_LEN. */
size_t env_encode(const env_cmd *c, uint8_t buf[ENV_MSG_MAX]);

const char *envelope_reason_name(env_reason r);

#ifdef __cplusplus
}
#endif
#endif
