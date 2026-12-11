/* hostsim.c: HOST SIMULATION of the Keeps Control controller loop in simulated
 * time.  Not QNX, not timing evidence.  Reuses envelope_check(), the plant,
 * the geometry and the seqlock mailbox from target/.
 *
 * Models, in simulated cycles (1 cycle = 1 ns):
 *   - arm_ctl: a release every P = 5 ms, reads the mailbox, controls, commits;
 *   - a scripted planner: waypoints for one pick (approach, descent, lift,
 *     carry), commands every 25 ms through envelope_check(), heartbeats
 *     every 50 ms;
 *   - a supervisor: observes planner death, or a heartbeat missed after 75 ms,
 *     advances the generation (fence), respawns generation 2; the first fresh
 *     command is applied only after the arm is settled (done in plant.c);
 *   - fault scripts: none, kill, hang, flood, freeze (writer frozen
 *     mid-record).
 * It writes the evidence ring of SPEC section 6.2 (docs/RING_FORMAT.md, version
 * 2: build and observed-fault identity in the header, SRC records naming the
 * command each RUN commit is sourced from).  The controller tells the door the
 * trusted held pose after every brake (R1 finding 9).
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "envelope.h"
#include "geometry.h"
#include "plant.h"
#include "seqlock.h"
#include "ring.h"

#define LABEL "HOST SIMULATION: not QNX, not timing evidence"
#define CPS 1000000000ull
#define MS (CPS / 1000ull)
#define US (CPS / 1000000ull)
#define NEVER UINT64_MAX

/* ---------------- options ---------------- */
typedef struct {
    const char *out, *stats, *run_id, *plan_file, *fault_phase;
    int fault;                 /* FT_* */
    double fault_at_s;         /* seconds from run start, if no phase */
    double fault_offset_ms;
    double duration_s;
    uint32_t seed;
    int jitter;
    long hook_omit, hook_delay;
    double hook_delay_frac;
    double respawn_ms;         /* planner process start-up, ms */
    double hb_timeout_ms;      /* T_hb: t_f to kill+fence for a hang */
    double flood_s;
} opts_t;

/* ---------------- plan ---------------- */
typedef struct { char name[16]; double th[2], vel, acc, dur_s; } wp_t;
static wp_t plan[32];
static int nplan;

static void plan_add(const char *name, double a, double b, double vel, double acc, double dur)
{
    wp_t *w = &plan[nplan++];
    memset(w, 0, sizeof *w);
    strncpy(w->name, name, 15);
    w->th[0] = a; w->th[1] = b; w->vel = vel; w->acc = acc; w->dur_s = dur;
}

static void plan_builtin(void)
{
    /* Joint angles from the IK of these tip positions (planar, y up, metres):
     *  approach (0.55,-0.02), descent (0.55,-0.20), lift (0.55,-0.02),
     *  carry (0.30,-0.02).  Elbow up.  Home tip (0.40, 0.10). */
    plan_add("approach", 0.5242, -1.3486, 0.8, 6.0, 1.6);
    plan_add("descent", 0.1439, -1.1751, 0.8, 6.0, 1.6);
    plan_add("lift", 0.5242, -1.3486, 0.8, 6.0, 1.2);
    plan_add("carry", 0.7743, -2.2983, 0.9, 6.0, 2.0);
}

static int plan_load(const char *path)
{
    char line[256];
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    nplan = 0;
    while (fgets(line, sizeof line, f)) {
        char name[16];
        double a, b, v, ac, d;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%15s %lf %lf %lf %lf %lf", name, &a, &b, &v, &ac, &d) == 6)
            plan_add(name, a, b, v, ac, d);
    }
    fclose(f);
    return nplan > 0 ? 0 : -1;
}

static double plan_phase_start(const char *name)
{
    double t = 0.0;
    int i;
    for (i = 0; i < nplan; i++) {
        if (strcmp(plan[i].name, name) == 0) return t;
        t += plan[i].dur_s;
    }
    return -1.0;
}

static const wp_t *plan_at(double t_s)
{
    double t = 0.0;
    int i;
    for (i = 0; i < nplan; i++) {
        t += plan[i].dur_s;
        if (t_s < t) return &plan[i];
    }
    return &plan[nplan - 1];
}

/* ---------------- simulation state ---------------- */
typedef struct { uint64_t t; int kind; uint32_t arg; } act_t;
enum { ACT_FAULT = 1, ACT_DIES, ACT_DEATH_NOTICE, ACT_KILL_HUNG, ACT_FENCE,
       ACT_ALERT, ACT_RESPAWN, ACT_READY, ACT_STRAGGLER };

static opts_t O;
static envelope_t env;
static mbox_t mbox;
static mbox_reader_t rdr;
static plant_t plant;
static ring_t ring;

static uint64_t T0, PERIOD, S_CYC;
static uint32_t cur_gen = 1;

static act_t acts[64];
static int nacts;

typedef struct {
    int alive, hung, flood, flood_started, frozen_pending, writer_frozen;
    uint32_t gen, seq;
    uint64_t start, next_cmd, next_hb, flood_next, flood_end;
} planner_t;
static planner_t pl;
static uint64_t hb_deadline = NEVER;
static uint64_t last_death_t = NEVER;
static int deaths;

/* stats */
static uint64_t st_flood_sent, st_invalid_sent, st_invalid_accepted, st_straggler_rejected;
static uint64_t st_writer_writes, st_cmd_sent;
static uint64_t flood_sec_rx[64];
static uint64_t flood_t_start, acc_flood0, acc_flood1;
static int flood_done;
static uint64_t t_fault_req, t_fault_obs, t_fence, t_respawn;
static int obs_fault;                         /* the fault type actually observed (header identity) */
static uint32_t rng_state;
static uint64_t plan_fp;                      /* fingerprint of the waypoint plan and fault schedule */

/* per plan phase: what the door said to each planner request (T11 asserts these) */
static struct { uint64_t sent, ok, rej[ENV_REASON_COUNT]; } phase_stat[32];

static void observe(uint64_t t, int ft)
{
    t_fault_obs = t;
    obs_fault = ft;
    ring_event(&ring, EV_FAULT_OBS, t, (uint32_t)ft, 0, 0);
}

static uint32_t rng(void)
{
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rng_state = x ? x : 0x9e3779b9u;
    return rng_state;
}

static void schedule(uint64_t t, int kind, uint32_t arg)
{
    if (nacts < 64) { acts[nacts].t = t; acts[nacts].kind = kind; acts[nacts].arg = arg; nacts++; }
}

/* Deliver one wire message to the door.  Returns the envelope verdict. */
static env_reason door(uint64_t now, const uint8_t *buf, size_t len, int is_invalid)
{
    env_cmd c;
    env_reason r = envelope_check(&env, buf, len, now, &c);
    if (r == ENV_OK) {
        mbox_payload_t p;
        if (is_invalid) st_invalid_accepted++;
        p.seq = c.seq; p.gen = c.generation; p.stamp = now;
        p.th_urad[0] = c.target_urad[0]; p.th_urad[1] = c.target_urad[1];
        p.vel_req = c.vel_req; p.acc_req = c.acc_req;
        if (pl.writer_frozen) {
            /* writer is stuck inside the record: nothing more is published */
        } else if (pl.frozen_pending) {
            pl.frozen_pending = 0; pl.writer_frozen = 1;
            mbox_write_frozen(&mbox, &p, 3);
            observe(now, FT_FREEZE);
        } else {
            mbox_write(&mbox, &p);
            st_writer_writes++;
        }
    }
    return r;
}

static env_cmd make_cmd(uint64_t now, uint32_t gen, uint32_t seq, const wp_t *w)
{
    env_cmd c;
    memset(&c, 0, sizeof c);
    c.seq = seq; c.generation = gen;
    c.timestamp = now - 200 * US;                  /* composed 200 us before arrival */
    c.target_urad[0] = (int32_t)llround(w->th[0] * 1e6);
    c.target_urad[1] = (int32_t)llround(w->th[1] * 1e6);
    c.vel_req = (uint16_t)llround(w->vel * 1e3);
    c.acc_req = (uint16_t)llround(w->acc * 1e3);
    return c;
}

static void planner_cmd(uint64_t now)
{
    uint8_t buf[ENV_MSG_MAX];
    const wp_t *w = plan_at((double)(now - pl.start) / (double)CPS);
    env_cmd c = make_cmd(now, pl.gen, ++pl.seq, w);
    size_t n = env_encode(&c, buf);
    env_reason r;
    int pi = (int)(w - plan);
    st_cmd_sent++;
    r = door(now, buf, n, 0);
    phase_stat[pi].sent++;
    if (r == ENV_OK) phase_stat[pi].ok++; else phase_stat[pi].rej[r]++;
}

/* One request of the flood: 10% valid and fresh, 90% invalid in rotating ways. */
static void flood_one(uint64_t now)
{
    uint8_t buf[ENV_MSG_MAX];
    size_t n;
    uint32_t r = rng() % 100;
    const wp_t *w = plan_at((double)(now - pl.start) / (double)CPS);
    env_cmd c;
    int invalid = 1;
    st_flood_sent++;
    {
        uint64_t sec = (now - flood_t_start) / CPS;
        if (sec < 64) flood_sec_rx[sec]++;
    }
    if (r < 10) {                                    /* valid and fresh */
        c = make_cmd(now, pl.gen, ++pl.seq, w);
        n = env_encode(&c, buf);
        invalid = 0;
    } else {
        c = make_cmd(now, pl.gen, ++pl.seq, w);
        n = env_encode(&c, buf);
        switch (r % 10) {
        case 0: buf[0] ^= 0x55; break;                          /* bad magic */
        case 1: n = 17; break;                                  /* short */
        case 2: c.timestamp = now - 400 * MS; n = env_encode(&c, buf); break; /* stale */
        case 3: c.generation = pl.gen + 1; n = env_encode(&c, buf); break;     /* wrong gen */
        case 4: c.seq = 0; n = env_encode(&c, buf); break;                     /* seq */
        case 5: c.target_urad[0] = 3500000; n = env_encode(&c, buf); break;    /* joint */
        case 6: c.vel_req = 4000; n = env_encode(&c, buf); break;              /* vel */
        case 7: c.acc_req = 0; n = env_encode(&c, buf); break;                 /* accel */
        case 8: n = 64; { int i; for (i = 0; i < 64; i++) buf[i] = (uint8_t)rng(); } break;
        default: n = 65; break;                                 /* oversize */
        }
    }
    if (invalid) st_invalid_sent++;
    door(now, buf, n, invalid);
}

/* ---------------- supervisor and fault machinery ---------------- */
static void do_act(const act_t *a)
{
    uint64_t t = a->t;
    switch (a->kind) {
    case ACT_FAULT:
        t_fault_req = t;
        ring_event(&ring, EV_FAULT_REQ, t, a->arg, 0, 0);
        if (a->arg == FT_KILL) schedule(t + 300 * US, ACT_DIES, 0);
        else if (a->arg == FT_HANG) pl.hung = 1;
        else if (a->arg == FT_FLOOD) {
            /* the request only starts the flooder; the onset is OBSERVED when the handler receives
             * the first flood request (R2 finding 8), see advance() */
            pl.flood = 1; pl.flood_started = 0; pl.flood_next = t + 100 * US;
        } else if (a->arg == FT_FREEZE) pl.frozen_pending = 1;
        break;
    case ACT_DIES:
        pl.alive = 0;
        schedule(t + 700 * US, ACT_DEATH_NOTICE, 0);
        break;
    case ACT_DEATH_NOTICE:
        observe(t, FT_KILL);
        ring_event(&ring, EV_DETECT, t, 1, 0, 0);
        hb_deadline = NEVER;
        schedule(t + 200 * US, ACT_FENCE, 0);
        schedule(t + 2 * MS, ACT_ALERT, 0);
        break;
    case ACT_KILL_HUNG:
        ring_event(&ring, EV_KILL, t, pl.gen, 0, 0);
        pl.alive = 0;
        schedule(t + 200 * US, ACT_FENCE, 0);
        break;
    case ACT_FENCE: {
        uint64_t delay;
        cur_gen++;
        envelope_set_generation(&env, cur_gen);
        t_fence = t;
        ring_event(&ring, EV_FENCE, t, cur_gen, 0, 0);
        schedule(t + 1 * MS, ACT_STRAGGLER, cur_gen - 1);   /* an in-flight old-generation command */
        delay = 500 * US;
        schedule(t + delay, ACT_RESPAWN, 0);
        break;
    }
    case ACT_ALERT:
        ring_event(&ring, EV_ALERT, t, cur_gen, 0, 0);
        break;
    case ACT_RESPAWN: {
        uint64_t startup = (uint64_t)(O.respawn_ms * (double)MS);
        t_respawn = t;
        /* Backoff: 0 s, then 500 ms if the planner dies again within 10 s. */
        if (deaths > 0 && last_death_t != NEVER && t - last_death_t < 10 * CPS) startup += 500 * MS;
        last_death_t = t; deaths++;
        ring_event(&ring, EV_RESPAWN, t, cur_gen, 0, 0);
        schedule(t + startup, ACT_READY, 0);
        break;
    }
    case ACT_READY:
        memset(&pl, 0, sizeof pl);
        pl.alive = 1; pl.gen = cur_gen;
        pl.start = t; pl.next_cmd = t + 1300 * US; pl.next_hb = t + 7 * MS;
        hb_deadline = t + 75 * MS;
        break;
    case ACT_STRAGGLER: {
        uint8_t buf[ENV_MSG_MAX];
        env_cmd c = make_cmd(t, a->arg, 1000000u, &plan[0]);
        size_t n = env_encode(&c, buf);
        if (door(t, buf, n, 1) != ENV_OK) st_straggler_rejected++;
        break;
    }
    }
}

/* Process everything strictly before time `upto`, in time order. */
static void advance(uint64_t upto)
{
    for (;;) {
        uint64_t best = NEVER;
        int src = 0, ai = -1, i;
        for (i = 0; i < nacts; i++)
            if (acts[i].t < best) { best = acts[i].t; src = 1; ai = i; }
        if (pl.alive && !pl.hung && !pl.flood && pl.next_cmd < best) { best = pl.next_cmd; src = 2; }
        if (pl.alive && !pl.hung && pl.next_hb < best) { best = pl.next_hb; src = 3; }
        if (pl.alive && pl.flood && pl.flood_next < best) { best = pl.flood_next; src = 4; }
        if (hb_deadline < best) { best = hb_deadline; src = 5; }
        if (best >= upto) return;
        if (src == 1) {
            act_t a = acts[ai];
            acts[ai] = acts[--nacts];
            do_act(&a);
        } else if (src == 2) {
            planner_cmd(best);
            pl.next_cmd += 25 * MS;
        } else if (src == 3) {
            hb_deadline = best + 75 * MS;               /* supervisor re-arms */
            pl.next_hb += 50 * MS;
        } else if (src == 4) {
            if (!pl.flood_started) {
                /* the first flood request reaches the handler: the observed onset and the start of the window */
                pl.flood_started = 1;
                flood_t_start = best; acc_flood0 = env.accepted;
                pl.flood_end = best + (uint64_t)(O.flood_s * (double)CPS);
                observe(best, FT_FLOOD);
            }
            if (best >= pl.flood_end) { pl.flood = 0; pl.next_cmd = best + 25 * MS; acc_flood1 = env.accepted; flood_done = 1; }
            else { flood_one(best); pl.flood_next += 500 * US; }
        } else if (src == 5) {
            /* missed heartbeat observed: hang */
            hb_deadline = NEVER;
            if (pl.alive && pl.hung) {
                observe(best, FT_HANG);
                ring_event(&ring, EV_DETECT, best, 2, 0, 0);
                schedule(best + 2 * MS, ACT_ALERT, 0);
                schedule(best + (uint64_t)(O.hb_timeout_ms * (double)MS), ACT_KILL_HUNG, 0);
            }
        }
    }
}

/* ---------------- main ---------------- */
static const char *fault_name(int f)
{
    switch (f) { case FT_KILL: return "kill"; case FT_HANG: return "hang";
                 case FT_FLOOD: return "flood"; case FT_FREEZE: return "freeze"; }
    return "none";
}

static void usage(void)
{
    fprintf(stderr,
        "usage: hostsim --out RING [--stats JSON] [--run-id ID] [--fault none|kill|hang|flood|freeze]\n"
        "  [--fault-at S | --fault-phase NAME [--fault-offset-ms MS]] [--duration S] [--seed N]\n"
        "  [--plan FILE] [--no-jitter] [--hook-omit ID] [--hook-delay ID [--hook-delay-frac F]]\n"
        "  [--respawn-ms MS] [--hb-timeout-ms MS] [--flood-s S]\n");
}

int main(int argc, char **argv)
{
    int i;
    uint32_t N, k;
    double dt;
    uint64_t t_fault_sched = 0;
    plant_mode prev_mode = PLANT_HOLD;
    int prev_run = 0;
    uint32_t src_seq = 0, src_gen = 0;
    uint64_t flood_min_rx = (uint64_t)-1;
    ring_meta meta;
    char run_id_buf[64];
    const double home[2] = { 1.0009, -1.9106 };
    envelope_cfg cfg;

    memset(&O, 0, sizeof O);
    O.run_id = NULL; O.duration_s = 20.0; O.seed = 1; O.jitter = 1;
    O.hook_omit = -1; O.hook_delay = -1; O.hook_delay_frac = 0.6;
    O.respawn_ms = 100.0; O.hb_timeout_ms = 250.0; O.flood_s = 20.0; O.fault_at_s = -1.0;
    O.fault_offset_ms = 0.0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (!strcmp(a, "--out") && v) { O.out = v; i++; }
        else if (!strcmp(a, "--stats") && v) { O.stats = v; i++; }
        else if (!strcmp(a, "--run-id") && v) { O.run_id = v; i++; }
        else if (!strcmp(a, "--plan") && v) { O.plan_file = v; i++; }
        else if (!strcmp(a, "--fault") && v) {
            if (!strcmp(v, "none")) O.fault = FT_NONE;
            else if (!strcmp(v, "kill")) O.fault = FT_KILL;
            else if (!strcmp(v, "hang")) O.fault = FT_HANG;
            else if (!strcmp(v, "flood")) O.fault = FT_FLOOD;
            else if (!strcmp(v, "freeze")) O.fault = FT_FREEZE;
            else { usage(); return 2; }
            i++;
        }
        else if (!strcmp(a, "--fault-at") && v) { O.fault_at_s = atof(v); i++; }
        else if (!strcmp(a, "--fault-phase") && v) { O.fault_phase = v; i++; }
        else if (!strcmp(a, "--fault-offset-ms") && v) { O.fault_offset_ms = atof(v); i++; }
        else if (!strcmp(a, "--duration") && v) { O.duration_s = atof(v); i++; }
        else if (!strcmp(a, "--seed") && v) { O.seed = (uint32_t)strtoul(v, NULL, 10); i++; }
        else if (!strcmp(a, "--no-jitter")) O.jitter = 0;
        else if (!strcmp(a, "--hook-omit") && v) { O.hook_omit = atol(v); i++; }
        else if (!strcmp(a, "--hook-delay") && v) { O.hook_delay = atol(v); i++; }
        else if (!strcmp(a, "--hook-delay-frac") && v) { O.hook_delay_frac = atof(v); i++; }
        else if (!strcmp(a, "--respawn-ms") && v) { O.respawn_ms = atof(v); i++; }
        else if (!strcmp(a, "--hb-timeout-ms") && v) { O.hb_timeout_ms = atof(v); i++; }
        else if (!strcmp(a, "--flood-s") && v) { O.flood_s = atof(v); i++; }
        else { usage(); return 2; }
    }
    if (!O.out) { usage(); return 2; }
    if (O.plan_file) {
        if (plan_load(O.plan_file) != 0) { fprintf(stderr, "hostsim: cannot read plan %s\n", O.plan_file); return 2; }
    } else {
        plan_builtin();
    }
    if (!O.run_id) {
        snprintf(run_id_buf, sizeof run_id_buf, "HS-%s-s%u", fault_name(O.fault), (unsigned)O.seed);
        O.run_id = run_id_buf;
    }
    /* the run ID is printed in the checker's banner: printable ASCII, at most 31
     * characters, and never the verdict phrase (R1 finding 6) */
    if (!ring_text_ok(O.run_id, 31)) {
        fprintf(stderr, "hostsim: run ID rejected (empty, over 31 characters, not printable ASCII, or contains the verdict phrase)\n");
        return 2;
    }
    rng_state = O.seed * 2654435761u + 12345u;

    printf("%s\n", LABEL);

    T0 = 1 * CPS;
    PERIOD = 5 * MS;
    S_CYC = 100 * MS;
    dt = (double)PERIOD / (double)CPS;
    N = (uint32_t)llround(O.duration_s * 200.0);
    ring_init(&ring, N + N / 2 + 512);   /* commits, plus one SRC record per accepted command (at most 50 per second) */

    /* TRIAL event: the seed and a fingerprint of the waypoint plan and fault schedule, so a matrix can
     * check that two builds ran matched trials (R2 item 4) */
    {
        char tb[128];
        int q;
        uint64_t fp = 1469598103934665603ull;
        for (q = 0; q < nplan; q++) {
            snprintf(tb, sizeof tb, "%s %.6f %.6f %.6f %.6f %.6f\n", plan[q].name, plan[q].th[0], plan[q].th[1],
                     plan[q].vel, plan[q].acc, plan[q].dur_s);
            fp = ring_fnv64(fp, tb, strlen(tb));
        }
        snprintf(tb, sizeof tb, "fault=%d phase=%s offset_ms=%.3f at_s=%.3f\n", O.fault,
                 O.fault_phase ? O.fault_phase : "-", O.fault_offset_ms, O.fault_at_s);
        fp = ring_fnv64(fp, tb, strlen(tb));
        plan_fp = fp;
        ring_event(&ring, EV_TRIAL, T0, O.seed, 0, plan_fp);
    }

    envelope_cfg_default(&cfg, CPS);
    cfg.home[0] = home[0]; cfg.home[1] = home[1];
    envelope_init(&env, &cfg, T0, 1);
    mbox_init(&mbox);
    /* the controller must never take a lock: refuse to run if the mailbox stamp or words are not lock-free (R2) */
    if (!mbox_lock_free(&mbox)) {
        fprintf(stderr, "hostsim: the mailbox stamp or payload words are not lock-free on this target: refusing to run\n");
        return 2;
    }
    mbox_reader_init(&rdr);
    plant_init(&plant, home);

    /* gen-1 planner starts 0.5 s after the run starts */
    memset(&pl, 0, sizeof pl);
    pl.alive = 1; pl.gen = 1; pl.start = T0 + 500 * MS;
    pl.next_cmd = pl.start + 1300 * US; pl.next_hb = pl.start + 7 * MS;
    hb_deadline = pl.start + 75 * MS;

    if (O.fault != FT_NONE) {
        double at;
        if (O.fault_phase) {
            double ps = plan_phase_start(O.fault_phase);
            if (ps < 0.0) { fprintf(stderr, "hostsim: no phase %s\n", O.fault_phase); return 2; }
            at = 0.5 + ps + O.fault_offset_ms / 1000.0;
        } else {
            at = O.fault_at_s >= 0.0 ? O.fault_at_s : 4.0;
        }
        t_fault_sched = T0 + (uint64_t)llround(at * (double)CPS);
        schedule(t_fault_sched, ACT_FAULT, (uint32_t)O.fault);
    }

    for (k = 0; k < N; k++) {
        uint64_t t_rel = T0 + (uint64_t)k * PERIOD;
        uint64_t lat, stamp;
        mbox_payload_t p;
        mbox_status st;
        plant_sp sp, *spp = NULL;
        plant_out po;
        uint8_t mode;
        memset(&p, 0, sizeof p);

        advance(t_rel);
        st = mbox_poll(&rdr, &mbox, t_rel, cur_gen, S_CYC, &p);
        if (st == MBOX_FRESH || st == MBOX_LAST_GOOD) {
            sp.gen = p.gen;
            sp.target[0] = p.th_urad[0] * 1e-6; sp.target[1] = p.th_urad[1] * 1e-6;
            sp.vel = p.vel_req * 1e-3; sp.acc = p.acc_req * 1e-3;
            spp = &sp;
        }
        plant_control(&plant, spp, dt, &po);
        /* tell the door where the arm is: braking means "between poses", settling into
         * hold gives the trusted held pose the next sweep starts from */
        if (po.mode == PLANT_BRAKE) {
            envelope_arm_braking(&env);
        } else if (po.mode == PLANT_HOLD && (prev_mode != PLANT_HOLD || !envelope_pose_known(&env))) {
            envelope_set_held_pose(&env, plant.hold);
        }
        prev_mode = po.mode;
        /* provenance: which command this RUN commit is sourced from */
        if (po.mode == PLANT_RUN && (prev_run == 0 || p.seq != src_seq || p.gen != src_gen)) {
            ring_src(&ring, p.seq, (uint8_t)p.gen, p.stamp, k);
            src_seq = p.seq; src_gen = p.gen;
        }
        prev_run = (po.mode == PLANT_RUN);
        lat = 40 * US + (O.jitter ? (rng() % (20 * US)) : 0);
        if (O.hook_delay >= 0 && (long)k == O.hook_delay) lat = (uint64_t)(O.hook_delay_frac * (double)PERIOD);
        stamp = t_rel + lat;
        mode = po.mode == PLANT_RUN ? M_RUN : (po.mode == PLANT_BRAKE ? M_BRAKE : M_HOLD);
        if (!(O.hook_omit >= 0 && (long)k == O.hook_omit))
            ring_commit(&ring, k, stamp, po.out, plant.th, plant.om, (uint8_t)cur_gen, mode, (uint8_t)po.src_gen);
        plant_integrate(&plant, &po, dt);
    }

    memset(&meta, 0, sizeof meta);
    meta.build = BUILD_BOUNDED;                 /* hostsim models the bounded build only */
    meta.fault = (uint8_t)obs_fault;
    if (obs_fault == FT_FLOOD) {
        int nsec = (int)O.flood_s, q;
        for (q = 0; q < nsec && q < 64; q++)
            if (flood_sec_rx[q] < flood_min_rx) flood_min_rx = flood_sec_rx[q];
        meta.flood_min_rx = (uint32_t)(flood_min_rx == (uint64_t)-1 ? 0 : flood_min_rx);
        meta.flood_accepted = (uint32_t)((flood_done ? acc_flood1 : env.accepted) - acc_flood0);
        meta.flood_ms = flood_done ? (uint32_t)(O.flood_s * 1000.0 + 0.5)
                                   : (uint32_t)((T0 + (uint64_t)N * PERIOD - flood_t_start) / MS);
    }
    meta.cps = CPS; meta.t0 = T0; meta.period = PERIOD; meta.total_releases = N;
    meta.clamp_count = plant.clamp_count;
    meta.run_id = O.run_id; meta.label = LABEL;
    meta.goal_urad[0] = (int32_t)llround(plan[nplan - 1].th[0] * 1e6);
    meta.goal_urad[1] = (int32_t)llround(plan[nplan - 1].th[1] * 1e6);
    meta.stale_ms = (uint32_t)(S_CYC / MS);
    meta.scene[0] = KC_L1; meta.scene[1] = KC_L2; meta.scene[2] = KC_HALF_WIDTH;
    meta.scene[3] = KC_BOX_X0; meta.scene[4] = KC_BOX_Y0; meta.scene[5] = KC_BOX_X1; meta.scene[6] = KC_BOX_Y1;
    meta.scene[7] = cfg.jmin[0]; meta.scene[8] = cfg.jmax[0]; meta.scene[9] = cfg.jmin[1]; meta.scene[10] = cfg.jmax[1];
    meta.scene[11] = PLANT_A_MAX;
    if (ring_write_file(&ring, &meta, O.out) != 0) { fprintf(stderr, "hostsim: cannot write %s\n", O.out); return 1; }

    if (O.stats) {
        FILE *f = fopen(O.stats, "w");
        int r, q;
        uint64_t min_rx = (uint64_t)-1;
        int secs = 0;
        if (!f) { fprintf(stderr, "hostsim: cannot write %s\n", O.stats); return 1; }
        fprintf(f, "{\n  \"label\": \"%s\",\n  \"run_id\": \"%s\",\n  \"fault\": \"%s\",\n", LABEL, O.run_id, fault_name(O.fault));
        fprintf(f, "  \"plan_fingerprint\": \"%016llx\",\n", (unsigned long long)plan_fp);
        fprintf(f, "  \"seed\": %u,\n  \"releases\": %u,\n  \"records\": %u,\n  \"ring_dropped\": %u,\n", (unsigned)O.seed, (unsigned)N, (unsigned)ring.n, (unsigned)ring.dropped);
        fprintf(f, "  \"envelope\": {\"received\": %llu, \"accepted\": %llu, \"rejects\": {",
                (unsigned long long)env.received, (unsigned long long)env.accepted);
        for (r = 1; r < ENV_REASON_COUNT; r++)
            fprintf(f, "%s\"%s\": %llu", r > 1 ? ", " : "", envelope_reason_name((env_reason)r), (unsigned long long)env.rejects[r]);
        fprintf(f, "}},\n");
        fprintf(f, "  \"planner\": {\"commands_sent\": %llu, \"writer_writes\": %llu, \"final_generation\": %u},\n",
                (unsigned long long)st_cmd_sent, (unsigned long long)st_writer_writes, (unsigned)cur_gen);
        fprintf(f, "  \"mailbox\": {\"reads\": %llu, \"fresh\": %llu, \"fallbacks\": %llu, \"expired\": %llu, \"none\": %llu, \"odd\": %llu, \"changed\": %llu, \"checksum_fail\": %llu, \"wrong_gen\": %llu},\n",
                (unsigned long long)rdr.reads, (unsigned long long)rdr.fresh, (unsigned long long)rdr.fallbacks,
                (unsigned long long)rdr.expired, (unsigned long long)rdr.none, (unsigned long long)rdr.odd,
                (unsigned long long)rdr.changed, (unsigned long long)rdr.checksum_fail, (unsigned long long)rdr.wrong_gen);
        fprintf(f, "  \"controller_clamp_count\": %llu,\n", (unsigned long long)plant.clamp_count);
        fprintf(f, "  \"straggler_old_generation_rejected\": %llu,\n", (unsigned long long)st_straggler_rejected);
        if (O.fault == FT_FLOOD) {
            double fs = O.flood_s;
            int nsec = (int)fs;
            for (secs = 0; secs < nsec && secs < 64; secs++)
                if (flood_sec_rx[secs] < min_rx) min_rx = flood_sec_rx[secs];
            fprintf(f, "  \"flood\": {\"sent\": %llu, \"invalid_sent\": %llu, \"invalid_accepted\": %llu, \"min_received_per_second\": %llu, \"duration_s\": %.1f, \"accepted_bound\": %.0f, \"accepted_during_flood\": %llu},\n",
                    (unsigned long long)st_flood_sent, (unsigned long long)st_invalid_sent,
                    (unsigned long long)st_invalid_accepted, (unsigned long long)(min_rx == (uint64_t)-1 ? 0 : min_rx),
                    fs, 50.0 * fs + 10.0,
                    (unsigned long long)((flood_done ? acc_flood1 : env.accepted) - acc_flood0));
        }
        fprintf(f, "  \"by_phase\": {");
        for (q = 0; q < nplan; q++) {
            fprintf(f, "%s\"%s\": {\"sent\": %llu, \"OK\": %llu", q ? ", " : "", plan[q].name,
                    (unsigned long long)phase_stat[q].sent, (unsigned long long)phase_stat[q].ok);
            for (r = 1; r < ENV_REASON_COUNT; r++)
                if (phase_stat[q].rej[r])
                    fprintf(f, ", \"%s\": %llu", envelope_reason_name((env_reason)r), (unsigned long long)phase_stat[q].rej[r]);
            fprintf(f, "}");
        }
        fprintf(f, "},\n");
        fprintf(f, "  \"phases\": [");
        {
            double t = 0.5;
            for (i = 0; i < nplan; i++) {
                fprintf(f, "%s{\"name\": \"%s\", \"start_s\": %.3f, \"end_s\": %.3f}", i ? ", " : "", plan[i].name, t, t + plan[i].dur_s);
                t += plan[i].dur_s;
            }
        }
        fprintf(f, "],\n");
        fprintf(f, "  \"fault_request_s\": %.6f, \"fault_observed_s\": %.6f, \"fence_s\": %.6f\n}\n",
                O.fault ? (double)(t_fault_req - T0) / (double)CPS : -1.0,
                O.fault ? (double)(t_fault_obs - T0) / (double)CPS : -1.0,
                t_fence ? (double)(t_fence - T0) / (double)CPS : -1.0);
        fclose(f);
    }
    printf("run %s: %u releases, %u records, fault %s: wrote %s\n", O.run_id, (unsigned)N, (unsigned)ring.n, fault_name(O.fault), O.out);
    return 0;
}
