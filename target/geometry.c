/* geometry.c: see geometry.h.  Portable C11. */
#include "geometry.h"
#include <math.h>

kc_arm kc_default_arm(void)
{
    kc_arm a = { KC_L1, KC_L2, KC_HALF_WIDTH };
    return a;
}

kc_box kc_default_box(void)
{
    kc_box b = { KC_BOX_X0, KC_BOX_Y0, KC_BOX_X1, KC_BOX_Y1 };
    return b;
}

void kc_fk(const kc_arm *arm, double th1, double th2, kc_vec2 *elbow, kc_vec2 *tip)
{
    kc_vec2 e, t;
    e.x = arm->l1 * cos(th1);
    e.y = arm->l1 * sin(th1);
    t.x = e.x + arm->l2 * cos(th1 + th2);
    t.y = e.y + arm->l2 * sin(th1 + th2);
    if (elbow) *elbow = e;
    if (tip) *tip = t;
}

double kc_point_box_dist(kc_vec2 p, const kc_box *b)
{
    double dx = 0.0, dy = 0.0;
    if (p.x < b->x0) dx = b->x0 - p.x; else if (p.x > b->x1) dx = p.x - b->x1;
    if (p.y < b->y0) dy = b->y0 - p.y; else if (p.y > b->y1) dy = p.y - b->y1;
    return sqrt(dx * dx + dy * dy);
}

static double point_seg_dist(kc_vec2 p, kc_vec2 a, kc_vec2 b)
{
    double abx = b.x - a.x, aby = b.y - a.y;
    double len2 = abx * abx + aby * aby;
    double t = 0.0;
    if (len2 > 0.0) {
        t = ((p.x - a.x) * abx + (p.y - a.y) * aby) / len2;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
    }
    {
        double cx = a.x + t * abx - p.x, cy = a.y + t * aby - p.y;
        return sqrt(cx * cx + cy * cy);
    }
}

/* Liang-Barsky slab test: does segment ab touch the closed box? */
static int seg_hits_box(kc_vec2 a, kc_vec2 b, const kc_box *box)
{
    double t0 = 0.0, t1 = 1.0;
    double dx = b.x - a.x, dy = b.y - a.y;
    double p[4], q[4];
    int i;
    p[0] = -dx; q[0] = a.x - box->x0;
    p[1] =  dx; q[1] = box->x1 - a.x;
    p[2] = -dy; q[2] = a.y - box->y0;
    p[3] =  dy; q[3] = box->y1 - a.y;
    for (i = 0; i < 4; i++) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0) return 0;
        } else {
            double r = q[i] / p[i];
            if (p[i] < 0.0) { if (r > t1) return 0; if (r > t0) t0 = r; }
            else            { if (r < t0) return 0; if (r < t1) t1 = r; }
        }
    }
    return 1;
}

double kc_seg_box_dist(kc_vec2 a, kc_vec2 b, const kc_box *box)
{
    double d, best;
    kc_vec2 c[4];
    int i;
    if (seg_hits_box(a, b, box)) return 0.0;
    /* Disjoint convex shapes: the minimum is attained at a vertex of one. */
    best = kc_point_box_dist(a, box);
    d = kc_point_box_dist(b, box);
    if (d < best) best = d;
    c[0].x = box->x0; c[0].y = box->y0;
    c[1].x = box->x1; c[1].y = box->y0;
    c[2].x = box->x1; c[2].y = box->y1;
    c[3].x = box->x0; c[3].y = box->y1;
    for (i = 0; i < 4; i++) {
        d = point_seg_dist(c[i], a, b);
        if (d < best) best = d;
    }
    return best;
}

double kc_pose_box_dist(const kc_arm *arm, double th1, double th2, const kc_box *box)
{
    kc_vec2 base = { 0.0, 0.0 }, e, t;
    double d1, d2;
    kc_fk(arm, th1, th2, &e, &t);
    d1 = kc_seg_box_dist(base, e, box);
    d2 = kc_seg_box_dist(e, t, box);
    return d1 < d2 ? d1 : d2;
}

double kc_path_box_dist(const kc_arm *arm, const double a[2], const double b[2],
                        const kc_box *box, double delta_rad)
{
    double d0 = fabs(b[0] - a[0]), d1 = fabs(b[1] - a[1]);
    double big = d0 > d1 ? d0 : d1;
    double best = 1e30;
    long n = 1, i;
    if (delta_rad > 0.0 && big > delta_rad) {
        n = (long)ceil(big / delta_rad);
    }
    for (i = 0; i <= n; i++) {
        double f = (double)i / (double)n;
        double d = kc_pose_box_dist(arm, a[0] + (b[0] - a[0]) * f,
                                    a[1] + (b[1] - a[1]) * f, box);
        if (d < best) best = d;
    }
    return best;
}

double kc_margin_m(const kc_arm *arm, double delta_rad, double amax, double dt)
{
    double e = delta_rad * 0.5 + amax * dt * dt / 8.0;
    return arm->half_width + (arm->l1 + arm->l2) * e + arm->l2 * e;
}
