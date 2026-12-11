/* geometry.h: planar 2-link arm geometry for Keeps Control (SPEC section 7,
 * "Conventions the bound relies on").  Portable C11, no OS calls.
 *
 * Conventions (exactly as SPEC section 7):
 *   - planar arm, fixed base at the origin, x to the right, y up;
 *   - theta1 is link 1's angle from the base x-axis;
 *   - theta2 is the elbow angle RELATIVE to link 1, so link 2's absolute
 *     angle is theta1 + theta2;
 *   - angles are unwrapped (never reduced modulo 2*pi);
 *   - the keep-out box is axis-aligned in the base frame;
 *   - links are segments with half-width w (carried in the margin).
 */
#ifndef KC_GEOMETRY_H
#define KC_GEOMETRY_H

#ifdef __cplusplus
extern "C" {
#endif

#define KC_PI 3.14159265358979323846
#define KC_DEG (KC_PI / 180.0)

typedef struct { double x, y; } kc_vec2;
typedef struct { double x0, y0, x1, y1; } kc_box;       /* x0 < x1, y0 < y1 */
typedef struct { double l1, l2, half_width; } kc_arm;

/* Default scene (proposed; the maintainer freezes it with the preregistration).
 * host/check.py carries its OWN copy of these numbers and compares them with
 * the scene block in the ring header; it never reads this file. */
#define KC_L1 0.40
#define KC_L2 0.30
#define KC_HALF_WIDTH 0.03
#define KC_BOX_X0 (-0.20)
#define KC_BOX_Y0 (-0.40)
#define KC_BOX_X1 0.00
#define KC_BOX_Y1 (-0.20)
#define KC_DELTA_RAD (0.1 * KC_DEG)  /* interpolation sub-step, per joint */

kc_arm kc_default_arm(void);
kc_box kc_default_box(void);

/* Forward kinematics: elbow and tip positions. */
void kc_fk(const kc_arm *arm, double th1, double th2, kc_vec2 *elbow, kc_vec2 *tip);

/* Distance from a point to the box (0 inside or on the border). */
double kc_point_box_dist(kc_vec2 p, const kc_box *box);

/* Distance from segment ab to the box; 0 when the segment touches or crosses. */
double kc_seg_box_dist(kc_vec2 a, kc_vec2 b, const kc_box *box);

/* Smallest distance from either link (as a segment) to the box. */
double kc_pose_box_dist(const kc_arm *arm, double th1, double th2, const kc_box *box);

/* Interpolate joint angles from a to b linearly in at most delta_rad per
 * joint per sub-step (always at least one sub-step) and return the smallest
 * pose-to-box distance over every sample, end points included. */
double kc_path_box_dist(const kc_arm *arm, const double a[2], const double b[2],
                        const kc_box *box, double delta_rad);

/* Margin m of SPEC section 7 for a measured commit interval dt (seconds):
 *   m = w + (L1 + L2) * (delta/2 + A_max*dt^2/8) + L2 * (delta/2 + A_max*dt^2/8)
 * delta is the sub-step in radians. */
double kc_margin_m(const kc_arm *arm, double delta_rad, double amax, double dt);

#ifdef __cplusplus
}
#endif
#endif
