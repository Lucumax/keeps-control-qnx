/* kc_plan.h: the waypoint plan the planner follows (same text format and the same built-in
 * plan as host/hostsim.c) and the fingerprint written into the TRIAL event.  Portable C11. */
#ifndef KC_PLAN_H
#define KC_PLAN_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { char name[16]; double th[2], vel, acc, dur_s; } kc_wp;
typedef struct { kc_wp wp[32]; int n; } kc_plan;

static inline void kc_plan_add(kc_plan *p, const char *name, double a, double b, double vel, double acc, double dur)
{
    kc_wp *w;
    if (p->n >= 32) return;
    w = &p->wp[p->n++];
    memset(w, 0, sizeof *w);
    { size_t n = strlen(name); if (n > 15) n = 15; memcpy(w->name, name, n); }
    w->th[0] = a; w->th[1] = b; w->vel = vel; w->acc = acc; w->dur_s = dur;
}

static inline void kc_plan_builtin(kc_plan *p)
{
    p->n = 0;
    kc_plan_add(p, "approach", 0.5242, -1.3486, 0.8, 6.0, 1.6);
    kc_plan_add(p, "descent", 0.1439, -1.1751, 0.8, 6.0, 1.6);
    kc_plan_add(p, "lift", 0.5242, -1.3486, 0.8, 6.0, 1.2);
    kc_plan_add(p, "carry", 0.7743, -2.2983, 0.9, 6.0, 2.0);
}

/* A waypoint name is 1 to 15 characters of [A-Za-z0-9_-] (Q7 item 9): it goes into the telemetry header, the ring and the fingerprint, so
 * nothing else is allowed in and nothing is silently cut to fit. */
static inline int kc_plan_name_ok(const char *s)
{
    size_t n = 0;
    for (; s[n]; n++) {
        char c = s[n];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-')) return 0;
    }
    return n >= 1 && n <= 15;
}

/* Parse the plan text (Q8 item 3: from memory, so what was hashed is what is parsed).  A line that is not a comment or blank must be a name
 * and five numbers with an acceptable name, or the WHOLE plan is refused (-1): a plan the launcher read differently from the planner would
 * be a different experiment. */
static inline int kc_plan_parse(kc_plan *p, const char *text, size_t len)
{
    size_t pos = 0;
    p->n = 0;
    while (pos < len) {
        char line[256], name[64], extra[8];
        double a, b, v, ac, d;
        size_t e = pos, k, n;
        while (e < len && text[e] != '\n') e++;
        n = e - pos;
        if (n >= sizeof line) { p->n = 0; return -1; }
        memcpy(line, text + pos, n); line[n] = 0;
        pos = e < len ? e + 1 : e;
        k = strspn(line, " \t\r");
        if (line[k] == '#' || line[k] == 0) continue;
        if (sscanf(line, "%63s %lf %lf %lf %lf %lf %7s", name, &a, &b, &v, &ac, &d, extra) != 6 || !kc_plan_name_ok(name) || p->n >= 32) { p->n = 0; return -1; }
        kc_plan_add(p, name, a, b, v, ac, d);
    }
    return p->n > 0 ? 0 : -1;
}

static inline int kc_plan_load(kc_plan *p, const char *path)
{
    static char buf[65536];
    size_t n;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    n = fread(buf, 1, sizeof buf, f);
    if (!feof(f)) { fclose(f); return -1; }
    fclose(f);
    return kc_plan_parse(p, buf, n);
}

/* Write the plan in the text format kc_plan_load reads, numbers exact (%.17g): the launcher's snapshot, which the planner and the shared
 * build's controller load instead of the original file (Q7 item 9).  Returns 0, or -1 on any write error. */
static inline int kc_plan_save(const kc_plan *p, const char *path)
{
    FILE *f = fopen(path, "w");
    int i, ok = 1;
    if (!f) return -1;
    for (i = 0; i < p->n; i++)
        if (fprintf(f, "%s %.17g %.17g %.17g %.17g %.17g\n", p->wp[i].name, p->wp[i].th[0], p->wp[i].th[1], p->wp[i].vel, p->wp[i].acc, p->wp[i].dur_s) < 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    return ok ? 0 : -1;
}

static inline const kc_wp *kc_plan_at(const kc_plan *p, double t_s)
{
    double t = 0.0;
    int i;
    for (i = 0; i < p->n; i++) {
        t += p->wp[i].dur_s;
        if (t_s < t) return &p->wp[i];
    }
    return &p->wp[p->n - 1];
}

/* The plan as the telemetry header shows it: {"name":..., "steps":[...]} for EVERY step (at most 32), serialised once by the
 * launcher from the plan it loaded, so a stream cannot show a different plan than the run used.  Returns the length, or -1
 * when `cap` is too small (the caller sizes it for 32 steps: 4096 is enough). */
static inline int kc_plan_json(const kc_plan *p, const char *name, char *out, size_t cap)
{
    size_t pn;
    int i, w;
    w = snprintf(out, cap, "{\"name\":\"%s\",\"steps\":[", name);
    if (w < 0 || (size_t)w >= cap) return -1;
    pn = (size_t)w;
    for (i = 0; i < p->n; i++) {
        w = snprintf(out + pn, cap - pn, "%s{\"name\":\"%s\",\"th\":[%.4f,%.4f],\"dur_s\":%.1f}", i ? "," : "",
                     p->wp[i].name, p->wp[i].th[0], p->wp[i].th[1], p->wp[i].dur_s);
        if (w < 0 || (size_t)w >= cap - pn) return -1;
        pn += (size_t)w;
    }
    w = snprintf(out + pn, cap - pn, "]}");
    if (w < 0 || (size_t)w >= cap - pn) return -1;
    return (int)(pn + (size_t)w);
}

/* Fingerprint of the waypoint plan and the fault schedule: FNV-1a 64 over the same text hostsim
 * hashes, so equal fingerprints mean the same plan and schedule.  (Opaque to the checker.) */
static inline uint64_t kc_plan_fingerprint(const kc_plan *p, int fault, const char *phase,
                                           double offset_ms, double at_s)
{
    char tb[160];
    uint64_t h = 1469598103934665603ull;
    int q, i, n;
    for (q = 0; q < p->n; q++) {
        n = snprintf(tb, sizeof tb, "%s %.6f %.6f %.6f %.6f %.6f\n", p->wp[q].name, p->wp[q].th[0],
                     p->wp[q].th[1], p->wp[q].vel, p->wp[q].acc, p->wp[q].dur_s);
        for (i = 0; i < n; i++) { h ^= (uint8_t)tb[i]; h *= 1099511628211ull; }
    }
    n = snprintf(tb, sizeof tb, "fault=%d phase=%s offset_ms=%.3f at_s=%.3f\n", fault,
                 phase ? phase : "-", offset_ms, at_s);
    for (i = 0; i < n; i++) { h ^= (uint8_t)tb[i]; h *= 1099511628211ull; }
    return h;
}

#endif
