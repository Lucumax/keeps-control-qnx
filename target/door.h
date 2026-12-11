/* door.h: the admission path shared by envelope_rm (bounded build: a resource manager, the kernel
 * names the sender) and arm_shared (shared build: a function call from the planner thread).
 * QNX only.  Everything portable is in envelope.c, ingress.c and seqlock.h; this file adds
 *   - the arm state the door must know (braking, held pose) read from the control block,
 *   - the generation and registered planner pid, read from the control block,
 *   - the mailbox write,
 *   - the heartbeat,
 *   - door counters for telemetry and the flood-exposure bookkeeping of SPEC section 7.
 * Single thread only: the door has one writer (SPEC 6.1 item 4). */
#ifndef KC_DOOR_H
#define KC_DOOR_H

#include "kc_qnx.h"
#include "ingress.h"

#define DOOR_FLOOD_SECS 64

typedef struct {
    envelope_t env;
    ingress_t ing;
    mbox_t *mb;
    kc_ctl_t *ctl;
    kc_ring_t *ring;
    uint32_t known_gen;
    uint32_t seen_hold_epoch;
    /* flood window (SPEC section 7: exposure counts only if the handler received at least 1,500
     * per second over at least 20 s) */
    uint64_t fl_onset, fl_last;
    uint64_t fl_acc0;
    uint64_t fl_acc_last;               /* accepted when the LAST flood request of the window was handled: the numerator's endpoint (Q6 item 12) */
    int fl_open;
    uint32_t sec_rx[DOOR_FLOOD_SECS];
    uint32_t fl_bins_done;
    uint32_t fl_min;
    /* Q5 item 3: the independent classifier's view of what was applied */
    uint32_t cl_last_seq;               /* last applied sequence number of the current generation, as the classifier saw it */
    uint32_t inv_events;                /* INVALID_APPLIED events written (capped) */
} door_t;

static inline void door_init(door_t *d, kc_ctl_t *ctl, mbox_t *mb, kc_ring_t *ring)
{
    envelope_cfg cfg;
    uint64_t now = kc_now();
    memset(d, 0, sizeof *d);
    envelope_cfg_default(&cfg, ctl->cps);
    cfg.home[0] = KC_HOME_TH1; cfg.home[1] = KC_HOME_TH2;
    d->ctl = ctl; d->mb = mb; d->ring = ring;
    d->known_gen = atomic_load(&ctl->cur_gen);
    envelope_init(&d->env, &cfg, now, d->known_gen);
    ingress_init(&d->ing, &d->env, 0);
    d->seen_hold_epoch = 0;
}

/* Bring the door up to date with the controller and the supervisor.  Mirrors host/hostsim.c: the
 * controller tells the door when it brakes and where it holds; the supervisor tells it the
 * generation and the registered planner. */
static inline void door_sync(door_t *d)
{
    kc_ctl_t *c = d->ctl;
    uint32_t g = atomic_load_explicit(&c->cur_gen, memory_order_acquire);
    uint32_t mode;
    if (g != d->known_gen) {
        envelope_set_generation(&d->env, g);
        d->known_gen = g;
        d->cl_last_seq = 0;
    }
    ingress_set_planner(&d->ing, atomic_load_explicit(&c->planner_pid, memory_order_acquire));
    mode = atomic_load_explicit(&c->mode, memory_order_acquire);
    if (mode == PLANT_BRAKE) {
        envelope_arm_braking(&d->env);
    } else if (mode == PLANT_HOLD) {
        uint32_t e1 = atomic_load_explicit(&c->hold_epoch, memory_order_acquire);
        if (e1 != d->seen_hold_epoch || !envelope_pose_known(&d->env)) {
            int tries;
            for (tries = 0; tries < 4; tries++) {
                double pose[2];
                uint32_t e2;
                pose[0] = (double)atomic_load_explicit(&c->hold_urad[0], memory_order_relaxed) * 1e-6;
                pose[1] = (double)atomic_load_explicit(&c->hold_urad[1], memory_order_relaxed) * 1e-6;
                e2 = atomic_load_explicit(&c->hold_epoch, memory_order_acquire);
                if (e2 == e1) {
                    envelope_set_held_pose(&d->env, pose);
                    d->seen_hold_epoch = e1;
                    break;
                }
                e1 = e2;
            }
        }
    }
}

static inline void door_publish_stats(door_t *d)
{
    kc_ctl_t *c = d->ctl;
    int r;
    atomic_store_explicit(&c->st_received, d->env.received, memory_order_relaxed);
    atomic_store_explicit(&c->st_accepted, d->env.accepted, memory_order_relaxed);
    for (r = 1; r < ENV_REASON_COUNT; r++) {
        atomic_store_explicit(&c->st_rejects[r], d->env.rejects[r], memory_order_relaxed);
        atomic_store_explicit(&c->st_slowest_reject[r], d->env.slowest_reject[r], memory_order_relaxed);
    }
}

static inline void door_flood_close_bins(door_t *d)
{
    uint32_t done = (uint32_t)((d->fl_last - d->fl_onset) / d->ctl->cps), i;
    uint32_t m = 0xffffffffu;
    if (done > DOOR_FLOOD_SECS) done = DOOR_FLOOD_SECS;
    if (done == d->fl_bins_done) return;
    d->fl_bins_done = done;
    for (i = 0; i < done; i++) if (d->sec_rx[i] < m) m = d->sec_rx[i];
    d->fl_min = (done == 0) ? 0 : m;
}

/* Flood bookkeeping.  `flood_src` is set when the kernel names the sender as one of the REGISTERED planner's flood threads (its
 * pid and uid match the registration; a secondary thread of any other process cannot start the window or count toward it) or
 * the caller is a flood thread (shared build).  The OBSERVED onset is the first such request the door receives (SPEC 6.2; never
 * the faultctl request stamp) AND only after the supervisor authorised a flood for the current generation (Q5 item 3: a registered
 * secondary thread that sends early is an ordinary rejected sender, not the start of the exposure).  Only requests from the
 * registered planner count as exposure (`from_planner`). */
static inline int door_flood_authorised(const door_t *d, uint64_t now)
{
    uint32_t g = atomic_load_explicit(&d->ctl->flood_auth_gen, memory_order_acquire);
    return g != 0 && g == d->known_gen && now >= atomic_load_explicit(&d->ctl->flood_auth_stamp, memory_order_relaxed);
}

static inline void door_flood_note(door_t *d, uint64_t now, int flood_src, int from_planner)
{
    uint32_t sec;
    if (!d->fl_onset) {
        if (!flood_src || !door_flood_authorised(d, now)) return;
        d->fl_onset = now;
        d->fl_acc0 = d->env.accepted;
        d->fl_acc_last = d->fl_acc0;
        d->fl_last = now;
        d->fl_open = 1;
        kc_evm(d->ring, EV_FAULT_OBS, now, FT_FLOOD, 0, 0);       /* the header's fault byte is derived from the first retained FAULT_OBS record by logd (Q6 item 8) */
    }
    /* The window ends at the last flood request seen before a second without one, and the accepted count ends at the same instant
     * (Q6 item 12): once closed it stays closed, a late request from a secondary thread changes neither number. */
    if (d->fl_open && now > d->fl_last + d->ctl->cps) d->fl_open = 0;
    if (!d->fl_open) return;
    if (flood_src) d->fl_last = now;
    sec = (uint32_t)((now - d->fl_onset) / d->ctl->cps);
    if (from_planner && sec < DOOR_FLOOD_SECS) d->sec_rx[sec]++;     /* only the registered workload counts as exposure (Q4 item 4) */
}

static inline void door_flood_publish(door_t *d)
{
    uint8_t *h;
    if (!d->fl_onset) return;
    h = d->ring->base;
    door_flood_close_bins(d);
    {
        uint32_t ms = (uint32_t)((d->fl_last - d->fl_onset) * 1000ull / d->ctl->cps);
        uint32_t acc = (uint32_t)(d->fl_acc_last - d->fl_acc0);
        uint32_t mn = d->fl_min;
        memcpy(h + H_FLOOD_MIN, &mn, 4);
        memcpy(h + H_FLOOD_ACC, &acc, 4);
        memcpy(h + H_FLOOD_MS, &ms, 4);
    }
}

/* The adapter's view of the one read: a copy out of the door's buffer.  A read that claimed more than it was asked for stays over-delivered. */
typedef struct { const uint8_t *p; size_t n, want; } door_mem_t;
static size_t door_mem_read(void *ctx, uint8_t *dst, size_t want)
{
    const door_mem_t *m = (const door_mem_t *)ctx;
    size_t n = m->n;
    if (n > m->want) return want + 1;                 /* over-delivered by the original read: the adapter calls it a framing error */
    if (n > want) n = want;
    if (n) memcpy(dst, m->p, n);
    return n;
}

/* One setpoint write.  `sender_pid`/`sender_uid` come from the kernel (resource manager) or are the
 * caller's own identity (shared build).  Returns the envelope verdict. */
static inline env_reason door_write(door_t *d, uint32_t sender_pid, uint32_t sender_uid, int flood_src,
                                    ingress_read_fn rd, void *ctx, size_t declared, uint64_t now)
{
    env_cmd c;
    env_reason r;
    uint32_t reg_gen;
    uint64_t t_in = now, t_out;
    int from_planner, sender_ok;
    kc_class cls;
    uint32_t cseq = 0;
    door_sync(d);
    /* uid check: a different uid is an unknown sender whatever its pid */
    if (sender_uid != d->ctl->planner_uid) sender_pid = 0xffffffffu;
    from_planner = sender_pid != 0xffffffffu && sender_pid == atomic_load_explicit(&d->ctl->planner_pid, memory_order_acquire);
    door_flood_note(d, now, flood_src && from_planner, from_planner);
    reg_gen = atomic_load_explicit(&d->ctl->planner_gen, memory_order_acquire);
    sender_ok = from_planner && reg_gen == d->known_gen;
    {   /* ONE read of at most 64 bytes of the message (Q6 item 3): the classifier and the envelope's adapter then work from the same
         * buffer, which nobody changes, with the same `now`.  The adapter's own read is a copy out of this buffer, not a second read of
         * the client's message. */
        uint8_t cb[ENV_MSG_MAX];
        size_t want = declared < ENV_MSG_MAX ? declared : ENV_MSG_MAX, got = 0;
        door_mem_t mem;
        memset(cb, 0, sizeof cb);
        if (want > 0 && rd) got = rd(ctx, cb, want);
        mem.p = cb; mem.n = got; mem.want = want;
        cls = kc_classify(cb, got > want ? want + 1 : got, declared, sender_ok, d->known_gen, d->cl_last_seq, now, d->ctl->cps, &cseq);
        atomic_fetch_add_explicit(&d->ctl->st_class[cls], 1u, memory_order_relaxed);
        r = ingress_write(&d->ing, sender_pid, reg_gen, door_mem_read, &mem, declared, now, &c);
    }
    /* Q7 item 1: the numerator's endpoint moves WITH the denominator's.  The window's length ends at the last flood request (fl_last);
     * the accepted count ends after that same request has been handled, this one included. */
    if (d->fl_open && d->fl_last == now) d->fl_acc_last = d->env.accepted;
    if (r == ENV_OK) {
        mbox_payload_t p;
        memset(&p, 0, sizeof p);
        p.seq = c.seq; p.gen = c.generation; p.stamp = now;
        p.th_urad[0] = c.target_urad[0]; p.th_urad[1] = c.target_urad[1];
        p.vel_req = c.vel_req; p.acc_req = c.acc_req;
        mbox_write(d->mb, &p);
        {   /* publish which command was accepted last: the injector watches this to see the phase */
            kc_ctl_t *k = d->ctl;
            atomic_fetch_add_explicit(&k->cmd_gate, 1u, memory_order_seq_cst);
            atomic_store_explicit(&k->cmd_th_urad[0], c.target_urad[0], memory_order_relaxed);
            atomic_store_explicit(&k->cmd_th_urad[1], c.target_urad[1], memory_order_relaxed);
            atomic_store_explicit(&k->cmd_stamp, now, memory_order_relaxed);
            atomic_store_explicit(&k->cmd_seq, c.seq, memory_order_relaxed);
            atomic_store_explicit(&k->cmd_gen, c.generation, memory_order_relaxed);
            atomic_store_explicit(&k->cmd_ts, c.timestamp, memory_order_relaxed);
            atomic_fetch_add_explicit(&k->cmd_gate, 1u, memory_order_seq_cst);
        }
        /* the link (Q5 item 3): what was applied, against what the classifier said about the same request */
        if (cls != KC_CL_VALID) {
            atomic_fetch_add_explicit(&d->ctl->st_invalid_applied, 1u, memory_order_relaxed);
            if (d->inv_events < 16) { d->inv_events++; kc_evm(d->ring, EV_INVALID_APPLIED, now, c.seq, (uint32_t)cls, now); }
        }
        if (c.seq > d->cl_last_seq) d->cl_last_seq = c.seq;
        if (c.seq & 0x80000000u) atomic_fetch_add_explicit(&d->ctl->st_invalid_accepted, 1u, memory_order_relaxed);
    }
    t_out = kc_now();
    if (r != ENV_OK) envelope_note_handler_time(&d->env, r, t_out - t_in);
    door_publish_stats(d);
    door_flood_publish(d);
    return r;
}

/* A heartbeat-shaped write from somebody who is not the registered planner: it is counted as a received request of class SENDER
 * so that the classes always add up to the requests received. */
static inline void door_note_rogue(door_t *d)
{
    atomic_fetch_add_explicit(&d->ctl->st_class[KC_CL_SENDER], 1u, memory_order_relaxed);
}

/* A heartbeat: only the registered planner of the current generation counts. */
static inline int door_heartbeat(door_t *d, uint32_t sender_pid, uint32_t sender_uid, uint64_t now)
{
    kc_ctl_t *c = d->ctl;
    uint32_t pid = atomic_load_explicit(&c->planner_pid, memory_order_acquire);
    if (pid == 0 || sender_pid != pid || sender_uid != c->planner_uid ||
        atomic_load_explicit(&c->planner_gen, memory_order_acquire) != atomic_load_explicit(&c->cur_gen, memory_order_acquire))
        return -1;
    atomic_store_explicit(&c->hb_gen, atomic_load_explicit(&c->planner_gen, memory_order_relaxed), memory_order_relaxed);
    atomic_store_explicit(&c->hb_stamp, now, memory_order_release);
    atomic_fetch_add_explicit(&c->st_hb, 1u, memory_order_relaxed);
    return 0;
}

/* One message to the door (Q7 item 9): the heartbeat test and the door share ONE read of the client's message.  An 8-byte write is first read
 * into a small buffer; if it carries the heartbeat magic it is a heartbeat, otherwise the door gets those same bytes back (a replay of what the
 * one read took), never a second read.  Returns DOOR_MSG_HEARTBEAT, DOOR_MSG_ROGUE_HEARTBEAT (a heartbeat from somebody who is not the
 * registered planner: counted as a rejected sender) or DOOR_MSG_WRITE with *r set to the envelope's verdict. */
enum { DOOR_MSG_HEARTBEAT = 0, DOOR_MSG_ROGUE_HEARTBEAT = 1, DOOR_MSG_WRITE = 2 };

typedef struct { const uint8_t *b; size_t n; } door_replay_t;
static size_t door_replay_read(void *c, uint8_t *dst, size_t want)
{
    const door_replay_t *r = (const door_replay_t *)c;
    size_t n = r->n < want ? r->n : want;
    memcpy(dst, r->b, n);
    return n;
}

static inline int door_message(door_t *d, uint32_t pid, uint32_t uid, int flood_src, ingress_read_fn rd, void *ctx, size_t want, uint64_t now, env_reason *r)
{
    if (want == 8) {
        uint8_t hb[8];
        size_t got = rd(ctx, hb, 8);
        if (got == 8 && memcmp(hb, KC_HB_MAGIC, 4) == 0) {
            if (door_heartbeat(d, pid, uid, now) != 0) {
                envelope_count_reject(&d->env, ENV_SENDER);       /* not the registered planner: a rogue sender, counted like any other */
                d->env.received++;
                door_note_rogue(d);
                door_publish_stats(d);
                return DOOR_MSG_ROGUE_HEARTBEAT;
            }
            return DOOR_MSG_HEARTBEAT;
        }
        {
            door_replay_t rp;
            rp.b = hb; rp.n = got;
            *r = door_write(d, pid, uid, flood_src, door_replay_read, &rp, want, now);
            return DOOR_MSG_WRITE;
        }
    }
    *r = door_write(d, pid, uid, flood_src, rd, ctx, want, now);
    return DOOR_MSG_WRITE;
}

#endif
