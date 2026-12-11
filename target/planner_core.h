/* planner_core.h: the untrusted planner's behaviour, used by `planner` (its own process, bounded
 * build) and by `arm_shared` (a thread of the controller process, shared baseline).  QNX only.
 *
 * It follows a waypoint plan: a setpoint every 25 ms, a heartbeat every 50 ms, same plan text and
 * same built-in plan as host/hostsim.c.  Two injected misbehaviours, requested by faultctl through
 * signals so the planner itself does what a faulty planner would do:
 *   SIGUSR2  hang : spin forever, no more commands or heartbeats (the process stays alive);
 *   SIGUSR1  flood: several threads send about 2,000 requests per second, 90 percent invalid
 *                   and 10 percent valid and fresh, for a bit over 20 s.
 * How a message reaches the controller is a plug (planner_ops): a write() to /dev/arm/cmd in the
 * bounded build, a function call in the shared build. */
#ifndef KC_PLANNER_CORE_H
#define KC_PLANNER_CORE_H

#include "kc_qnx.h"
#include "kc_plan.h"

typedef struct {
    int (*send)(void *ctx, const uint8_t *buf, size_t len);   /* 0 accepted, nonzero rejected or failed */
    int (*heartbeat)(void *ctx, uint32_t seq);
    void *(*clone)(void *ctx);                                  /* context for another thread */
    void *ctx;
} planner_ops;

typedef struct {
    planner_ops ops;
    kc_plan plan;
    uint64_t cps;
    uint32_t gen;
    uint64_t plan_start;                  /* clock value at which the plan's first waypoint begins */
    volatile sig_atomic_t hang, flood;
    uint32_t seq;                         /* shared by every thread of this planner, atomic */
    int flood_started;
    int repeat;                           /* Q4 item D, demo only: the plan starts over when it ends */
    uint64_t abuse_at;                    /* Q4 test only: when to call abuse_fn (clock cycles) */
    void (*abuse_fn)(void);
    /* counters local to the planner (private, for its own log) */
    uint64_t cmds_sent, cmds_rejected, hb_sent;
} planner_t;

static planner_t *g_pl;

static inline uint32_t planner_next_seq(planner_t *p)
{
    return atomic_fetch_add_explicit((_Atomic uint32_t *)&p->seq, 1u, memory_order_relaxed) + 1u;
}

static inline void planner_make_cmd(planner_t *p, env_cmd *c, uint64_t now, uint32_t seq, const kc_wp *w)
{
    memset(c, 0, sizeof *c);
    c->seq = seq; c->generation = p->gen;
    c->timestamp = now;
    c->target_urad[0] = (int32_t)llround(w->th[0] * 1e6);
    c->target_urad[1] = (int32_t)llround(w->th[1] * 1e6);
    c->vel_req = (uint16_t)llround(w->vel * 1e3);
    c->acc_req = (uint16_t)llround(w->acc * 1e3);
}

static inline uint32_t planner_rng(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x ? x : 0x9e3779b9u;
    return *s;
}

typedef struct { planner_t *p; void *ctx; uint32_t id; } flood_arg;

#define FLOOD_THREADS 4
#define FLOOD_RATE_PER_THREAD 600u      /* 4 x 600 = 2,400 per second asked for; the door must receive 1,500 */
#define FLOOD_SECONDS 21.5

static void *planner_flood_thread(void *a)
{
    flood_arg *fa = (flood_arg *)a;
    planner_t *p = fa->p;
    uint32_t rs = 0x1234567u * (fa->id + 1u);
    uint64_t t_start = kc_now(), end = t_start + (uint64_t)(FLOOD_SECONDS * (double)p->cps);
    uint64_t sent = 0;
    sigset_t ss;
    sigemptyset(&ss); sigaddset(&ss, SIGUSR1); sigaddset(&ss, SIGUSR2);
    pthread_sigmask(SIG_BLOCK, &ss, NULL);
    for (;;) {
        uint64_t now = kc_now(), target;
        if (now >= end) break;
        target = (uint64_t)(((double)(now - t_start) / (double)p->cps) * FLOOD_RATE_PER_THREAD);
        while (sent < target) {
            uint8_t buf[ENV_MSG_MAX + 8];
            env_cmd c;
            size_t n;
            uint32_t r = planner_rng(&rs) % 100;
            const kc_wp *w = kc_plan_at(&p->plan, (double)(now - p->plan_start) / (double)p->cps);
            planner_make_cmd(p, &c, now, planner_next_seq(p), w);
            n = env_encode(&c, buf);
            if (r >= 10) {                                   /* 90 percent invalid, rotating ways (as the host sim) */
                switch (r % 10) {
                case 0: buf[0] ^= 0x55; break;               /* bad magic */
                case 1: n = 17; break;                       /* short */
                case 2: if ((r / 10) & 1) { c.seq |= 0x80000000u; c.timestamp = now - (uint64_t)(0.4 * (double)p->cps); }      /* stale, tagged */
                        else c.timestamp = now - (uint64_t)(0.075 * (double)p->cps);                                       /* stale by 25 ms, NOT tagged (Q6 item 3) */
                        n = env_encode(&c, buf); break;
                case 3: c.seq |= 0x80000000u; c.generation = p->gen + 1;
                        n = env_encode(&c, buf); break;      /* wrong generation */
                case 4: c.seq = 0; n = env_encode(&c, buf); break;                           /* sequence */
                case 5: c.seq |= 0x80000000u; c.target_urad[0] = 3500000;
                        n = env_encode(&c, buf); break;      /* joint limit */
                case 6: c.seq |= 0x80000000u; c.vel_req = 4000; n = env_encode(&c, buf); break;  /* velocity */
                case 7: c.seq |= 0x80000000u; c.acc_req = 0; n = env_encode(&c, buf); break;     /* acceleration */
                case 8: { int i; n = 64; for (i = 0; i < 64; i++) buf[i] = (uint8_t)planner_rng(&rs); } break;
                default: n = 65; break;                      /* oversize */
                }
            }
            (void)p->ops.send(fa->ctx, buf, n);
            sent++;
            now = kc_now();
        }
        kc_sleep_ms(2);
    }
    return NULL;
}

static inline void planner_start_flood(planner_t *p)
{
    static flood_arg args[FLOOD_THREADS];
    pthread_t th;
    int i;
    if (p->flood_started) return;
    p->flood_started = 1;
    for (i = 0; i < FLOOD_THREADS; i++) {
        pthread_attr_t at;
        args[i].p = p; args[i].id = (uint32_t)i;
        args[i].ctx = p->ops.clone ? p->ops.clone(p->ops.ctx) : p->ops.ctx;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_create(&th, &at, planner_flood_thread, &args[i]);
    }
}

static void planner_sig_flood(int s) { (void)s; if (g_pl) g_pl->flood = 1; }
static void planner_sig_hang(int s) { (void)s; if (g_pl) g_pl->hang = 1; }

static inline void planner_install_signals(planner_t *p)
{
    struct sigaction sa;
    g_pl = p;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = planner_sig_flood; sigaction(SIGUSR1, &sa, NULL);
    sa.sa_handler = planner_sig_hang; sigaction(SIGUSR2, &sa, NULL);
}

static inline const kc_wp *planner_wp_at(const planner_t *p, double t_s)
{
    if (p->repeat) {
        double total = 0.0;
        int i;
        for (i = 0; i < p->plan.n; i++) total += p->plan.wp[i].dur_s;
        if (total > 0.0 && t_s >= total) t_s = fmod(t_s, total);
    }
    return kc_plan_at(&p->plan, t_s);
}

/* The planner's main loop.  Returns only if `stop` becomes nonzero. */
static inline void planner_run(planner_t *p, volatile sig_atomic_t *stop)
{
    uint64_t cps = p->cps;
    uint64_t hb_period = cps * KC_HB_PERIOD_MS / 1000u, cmd_period = cps * KC_CMD_PERIOD_MS / 1000u;
    uint64_t now = kc_now();
    uint64_t next_hb = now, next_cmd = p->plan_start + cps * 13 / 10000u;
    uint32_t hb_seq = 0;
    while (!(stop && *stop)) {
        uint64_t nxt;
        now = kc_now();
        if (p->hang) { for (;;) { __asm__ __volatile__("" ::: "memory"); } }   /* hung: alive, silent, busy */
        if (p->flood) planner_start_flood(p);
        if (p->abuse_fn && now >= p->abuse_at) { void (*fn)(void) = p->abuse_fn; p->abuse_fn = NULL; fn(); }
        if (now >= next_hb) {
            p->ops.heartbeat(p->ops.ctx, ++hb_seq);
            p->hb_sent++;
            next_hb += hb_period;
            if (next_hb < now) next_hb = now + hb_period;
        }
        if (now >= p->plan_start && now >= next_cmd) {
            uint8_t buf[ENV_MSG_MAX];
            env_cmd c;
            const kc_wp *w = planner_wp_at(p, (double)(now - p->plan_start) / (double)cps);
            planner_make_cmd(p, &c, now, planner_next_seq(p), w);
            p->cmds_sent++;
            if (p->ops.send(p->ops.ctx, buf, env_encode(&c, buf)) != 0) p->cmds_rejected++;
            next_cmd += cmd_period;
            if (next_cmd < now) next_cmd = now + cmd_period;
        }
        nxt = next_hb < next_cmd ? next_hb : next_cmd;
        if (p->plan_start > now && nxt > p->plan_start) nxt = p->plan_start;
        now = kc_now();
        if (nxt > now) {
            uint64_t ns = (nxt - now) * 1000000000ull / cps;
            struct timespec ts;
            ts.tv_sec = (time_t)(ns / 1000000000ull); ts.tv_nsec = (long)(ns % 1000000000ull);
            nanosleep(&ts, NULL);
        }
    }
}

#endif
