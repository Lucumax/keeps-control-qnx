/* kc_manifest.h: the trial manifest (Q4 item 3).  One text file per trial drives BOTH the launcher and the fault injector
 * (faultctl), and its sha256 goes into the evidence ring (MANIFEST0 and MANIFEST1 events), so the checker can compare what the
 * ring recorded with what the file said.  Format, one `key=value` per line, first line `kcm 1`, LF only:
 *   run_id=..   build=bounded|shared   period_ms=..   duration_s=..   seed=..   plan=builtin
 *   fault=none|kill|hang|flood   phase=approach|descent|lift|carry   offset_ms=..   scored=0|1
 * `phase` and `offset_ms` are required when fault is not none: the injector fires when it OBSERVES the first command of that
 * phase accepted by the door (not at a clock time), then waits offset_ms.  A scored manifest (scored=1) refuses test hooks. */
#ifndef KC_MANIFEST_H
#define KC_MANIFEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sha256.h"
#include "kc_plan.h"

typedef struct {
    char run_id[32], build[16], plan[64], phase[16], fault[16];
    double period_ms, duration_s, offset_ms;
    uint32_t seed;
    int scored;
    uint8_t sha[32];
} kc_manifest;

static inline int kc_manifest_load(kc_manifest *m, const char *path, char *err, size_t errn)
{
    char line[256];
    FILE *f = fopen(path, "rb");
    kc_sha256_t sh;
    int first = 1, have = 0;
    enum { H_RUN = 1, H_BUILD = 2, H_PERIOD = 4, H_DUR = 8, H_SEED = 16, H_PLAN = 32, H_FAULT = 64 };
    if (!f) { snprintf(err, errn, "cannot open %s", path); return -1; }
    memset(m, 0, sizeof *m);
    kc_sha256_init(&sh);
    while (fgets(line, sizeof line, f)) {
        char *eq, *nl;
        size_t n = strlen(line);
        kc_sha256_update(&sh, line, n);
        nl = strchr(line, '\n');
        if (!nl && !feof(f)) { snprintf(err, errn, "line too long"); fclose(f); return -1; }
        if (nl) *nl = 0;
        if (first) {
            first = 0;
            if (strcmp(line, "kcm 1") != 0) { snprintf(err, errn, "first line must be 'kcm 1'"); fclose(f); return -1; }
            continue;
        }
        if (!line[0]) continue;
        eq = strchr(line, '=');
        if (!eq) { snprintf(err, errn, "not key=value: %s", line); fclose(f); return -1; }
        *eq++ = 0;
        if (!strcmp(line, "run_id")) { snprintf(m->run_id, sizeof m->run_id, "%s", eq); have |= H_RUN; }
        else if (!strcmp(line, "build")) { snprintf(m->build, sizeof m->build, "%s", eq); have |= H_BUILD; }
        else if (!strcmp(line, "period_ms")) { m->period_ms = atof(eq); have |= H_PERIOD; }
        else if (!strcmp(line, "duration_s")) { m->duration_s = atof(eq); have |= H_DUR; }
        else if (!strcmp(line, "seed")) { m->seed = (uint32_t)strtoul(eq, NULL, 10); have |= H_SEED; }
        else if (!strcmp(line, "plan")) { snprintf(m->plan, sizeof m->plan, "%s", eq); have |= H_PLAN; }
        else if (!strcmp(line, "fault")) { snprintf(m->fault, sizeof m->fault, "%s", eq); have |= H_FAULT; }
        else if (!strcmp(line, "phase")) snprintf(m->phase, sizeof m->phase, "%s", eq);
        else if (!strcmp(line, "offset_ms")) m->offset_ms = atof(eq);
        else if (!strcmp(line, "scored")) m->scored = atoi(eq);
        else { snprintf(err, errn, "unknown key %s", line); fclose(f); return -1; }
    }
    fclose(f);
    kc_sha256_final(&sh, m->sha);
    if (have != 127) { snprintf(err, errn, "a required key is missing"); return -1; }
    if (strcmp(m->build, "bounded") && strcmp(m->build, "shared")) { snprintf(err, errn, "build must be bounded or shared"); return -1; }
    if (strcmp(m->fault, "none") && strcmp(m->fault, "kill") && strcmp(m->fault, "hang") && strcmp(m->fault, "flood")) { snprintf(err, errn, "fault must be none, kill, hang or flood"); return -1; }
    if (strcmp(m->fault, "none") && !m->phase[0]) { snprintf(err, errn, "a fault needs a phase"); return -1; }
    if (strcmp(m->plan, "builtin")) { snprintf(err, errn, "only plan=builtin is supported"); return -1; }
    return 0;
}

/* index of the builtin plan's waypoint named `phase` (0-based), or -1 */
static inline int kc_manifest_phase_index(const char *phase)
{
    kc_plan p;
    int i;
    kc_plan_builtin(&p);
    for (i = 0; i < p.n; i++) if (!strcmp(p.wp[i].name, phase)) return i;
    return -1;
}

#endif
