/* logd: copies the evidence ring out of shared memory after a run (SPEC section 6.2: "logd copies it
 * to results/ after each trial").  QNX 8.0 only.  Low priority: it does nothing during the run.
 *
 * It waits until the controller says the run is done or the supervisor saw the controller die, then
 * QUIESCES (Q4 item 9, Q5 item 9): stops the door and the telemetry server and waits for them (and the controller process) to
 * exit, records the door's final counters in the ring (DOOR_STATS, DOOR_CLASS), then CLOSES the ring: every writer announces each
 * append in a shared counter before it looks at the closed flag (kc_ring_put), so once the flag is set and the counter is zero no
 * writer is in the middle of a record and none can start one.  A counter that does not reach zero fails the run.  Only then it
 * copies.  Every write is checked (fwrite, fflush, fsync, fclose, rename); the marker is written under a temporary name after all
 * of them succeeded and renamed into place: `.done` exists only if every write did, otherwise `.failed` with the reason.  Writes
 *   <rundir>/<run_id>.ring        the dump, docs/RING_FORMAT.md version 2
 *   <rundir>/<run_id>.stats.txt   the door counters (private, not part of the ring)
 *   <rundir>/<run_id>.done        written last
 * A record whose kind byte is still the 0xFF fill was reserved but never completed (its writer was
 * killed in the middle); it is left out and counted as dropped, so a clean verdict is withheld. */
#include <signal.h>
#include "kc_qnx.h"

/* Is this writer still there?  A pid that no longer exists, or the controller after the supervisor recorded its death, is dead. */
static int writer_alive(uint32_t pid, void *ctx)
{
    kc_ctl_t *c = (kc_ctl_t *)ctx;
    if (pid == atomic_load(&c->controller_pid) && atomic_load(&c->controller_dead)) return 0;
    return kill((pid_t)pid, 0) == 0 || errno != ESRCH;
}

int main(void)
{
    kc_ctl_t *ctl = (kc_ctl_t *)kc_shm_map(KC_SHM_CTL, sizeof(kc_ctl_t), 0, 1);
    void *rb = kc_shm_map(KC_SHM_RING, RING_HDR_SIZE, 0, 0);
    kc_ring_t ring;
    char path[200], tmp[216];
    uint64_t waited_ms = 0, limit_ms;
    uint32_t n, i, torn = 0, kept = 0, cap, dropped, salvaged = 0;
    uint8_t hdr[RING_HDR_SIZE];
    FILE *f;
    int rc;
    uint8_t *out = NULL;
    int quiet = 0, acked = 1;
    const char *fail = NULL;

    if (!ctl || !rb) { perror("logd: map shared objects"); return 1; }
    cap = *(uint32_t *)((uint8_t *)rb + H_CAP);
    munmap(rb, RING_HDR_SIZE);
    rb = kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 0, 0);
    if (!rb) { perror("logd: map ring"); return 1; }
    kc_ring_attach(&ring, rb);
    atomic_store(&ctl->logd_pid, (uint32_t)getpid());
    rc = kc_set_fifo(KC_PRIO_LOGD);
    if (rc) fprintf(stderr, "logd: priority %d: %s\n", KC_PRIO_LOGD, strerror(rc));

    limit_ms = ctl->total_releases * ctl->period_ns / 1000000ull + 60000ull;
    for (;;) {
        if (atomic_load_explicit(&ctl->done, memory_order_acquire) &&
            (atomic_load_explicit(&ctl->shutdown, memory_order_acquire) || waited_ms > 3000)) break;
        if (atomic_load_explicit(&ctl->controller_dead, memory_order_acquire)) { kc_sleep_ms(1000); break; }
        if (waited_ms > limit_ms) break;
        kc_sleep_ms(100);
        waited_ms += 100;
    }
    {   /* quiesce: stop the door and telemetry, wait until they and the controller process are gone */
        uint32_t rm = atomic_load(&ctl->rm_pid), tp = atomic_load(&ctl->tele_pid), cp = atomic_load(&ctl->controller_pid);
        int w;
        if (rm) kill((pid_t)rm, SIGTERM);
        if (tp) kill((pid_t)tp, SIGTERM);
        for (w = 0; w < 100; w++) {                                  /* up to 5 s */
            int alive = (rm && kill((pid_t)rm, 0) == 0) || (tp && kill((pid_t)tp, 0) == 0) || (cp && kill((pid_t)cp, 0) == 0);
            if (!alive) break;
            kc_sleep_ms(50);
        }
        /* The shutdown is ACKNOWLEDGED when those processes are gone (Q6 item 7).  A door that is still running can still change its
         * counters and write ring records: nothing below may read them as final. */
        acked = !((rm && kill((pid_t)rm, 0) == 0) || (tp && kill((pid_t)tp, 0) == 0) || (cp && kill((pid_t)cp, 0) == 0));
        if (cp && !atomic_load_explicit(&ctl->controller_dead, memory_order_acquire) && !acked) acked = 0;
    }
    if (!acked) { fail = "the door, the telemetry server or the controller did not stop when asked: counters and ring not read"; goto marker; }
    {   /* the door's last word, written by logd (the door has stopped): the tagged commands it accepted, accepted, received, and the
         * independent classifier's totals: invalid, valid, and applied although called invalid */
        kc_ring_t rw;
        void *wb = kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 0, 1);
        if (wb) {
            uint64_t inv = 0, val = atomic_load(&ctl->st_class[KC_CL_VALID]);
            int q;
            for (q = 1; q < KC_CL_COUNT; q++) inv += atomic_load(&ctl->st_class[q]);
            kc_ring_attach(&rw, wb);
            kc_ev(&rw, EV_DOOR_STATS, kc_now(), (uint32_t)atomic_load(&ctl->st_invalid_accepted), (uint32_t)atomic_load(&ctl->st_accepted),
                  (uint64_t)atomic_load(&ctl->st_received));
            kc_ev(&rw, EV_DOOR_CLASS, kc_now(), (uint32_t)inv, (uint32_t)val, (uint64_t)atomic_load(&ctl->st_invalid_applied));
        } else { perror("logd: map ring for the door's counters"); fail = "door counters not recorded"; }
    }
    {   /* close the ring and wait for every writer that was inside an append (Q5 item 9) */
        int w;
        atomic_store_explicit(&ctl->ring_closed, 1u, memory_order_seq_cst);
        /* Q7 item 7: the counts are per writer.  A writer with an append in flight that is VERIFIED DEAD (killed inside the append: the
         * shared-build kill trial is exactly this) has left one torn record, which the copy below counts as dropped; the ring is still
         * copied and the number of such writers is recorded.  An in-flight writer that is alive for the whole wait aborts the copy. */
        for (w = 0; w < 300; w++) {
            if (kc_ring_gate_check(ctl, writer_alive, ctl, &salvaged) == 0) break;
            kc_sleep_ms(10);                                                                      /* up to 3 s */
        }
        quiet = kc_ring_gate_check(ctl, writer_alive, ctl, &salvaged) == 0;
    }
    /* a LIVE writer is inside an append, so the ring is not a snapshot of anything.  Abort: no copy, no .done. */
    if (!quiet) { fail = "a ring writer did not finish its append before the ring was closed: ring not copied"; goto marker; }
    if (salvaged) fprintf(stderr, "logd: %u ring writer(s) died inside an append; their torn records are counted as dropped\n", (unsigned)salvaged);

    memcpy(hdr, ring.base, RING_HDR_SIZE);
    n = atomic_load(ring.n);
    if (n > cap) n = cap;
    dropped = atomic_load(ring.dropped);
    out = (uint8_t *)malloc((size_t)(n ? n : 1) * RING_REC_SIZE);
    if (!out) { perror("logd: malloc"); return 1; }
    for (i = 0; i < n; i++) {
        const uint8_t *r = ring.recs + (size_t)i * RING_REC_SIZE;
        if (r[4] == 0xFF) { torn++; continue; }
        memcpy(out + (size_t)kept * RING_REC_SIZE, r, RING_REC_SIZE);
        kept++;
    }
    {   /* the header of the dump: the live header with the final counts */
        uint32_t v = kept;
        uint32_t dp = dropped + torn;
        memcpy(hdr + H_NREC, &v, 4);
        memcpy(hdr + H_DROPPED, &dp, 4);
    }
    {   /* the header's fault byte comes from the first RETAINED FAULT_OBS record, in record order (Q6 item 8), not from a byte whichever
         * writer got there first; none retained: 0 */
        uint32_t q;
        hdr[H_FAULT] = 0;
        for (q = 0; q < kept; q++) {
            const uint8_t *r = out + (size_t)q * RING_REC_SIZE;
            uint32_t code, a;
            memcpy(&code, r, 4); memcpy(&a, r + 16, 4);
            if (r[4] == REC_EVENT && code == EV_FAULT_OBS) { hdr[H_FAULT] = (uint8_t)a; break; }
        }
    }
    snprintf(path, sizeof path, "%s/%s.ring", ctl->rundir, ctl->run_id);
    snprintf(tmp, sizeof tmp, "%s.part", path);
    f = fopen(tmp, "wb");
    if (!f) { perror("logd: create ring file"); fail = "cannot create the ring file"; }
    else {
        int bad = 0;
        if (fwrite(hdr, 1, RING_HDR_SIZE, f) != RING_HDR_SIZE) bad = 1;
        if (kept && fwrite(out, RING_REC_SIZE, kept, f) != kept) bad = 1;
        if (fflush(f) != 0) bad = 1;
        if (fsync(fileno(f)) != 0) bad = 1;
        if (fclose(f) != 0) bad = 1;
        if (bad) fail = "writing the ring file failed";
        else if (rename(tmp, path) != 0) fail = "renaming the ring file failed";
    }

    snprintf(path, sizeof path, "%s/%s.stats.txt", ctl->rundir, ctl->run_id);
    f = fopen(path, "w");
    if (!f) { if (!fail) fail = "cannot create the stats file"; }
    else {
        int r;
        fprintf(f, "run %s build %u\n", ctl->run_id, (unsigned)ctl->build);
        fprintf(f, "records kept %u reserved %u dropped %u torn %u\n", (unsigned)kept, (unsigned)atomic_load(ring.n), (unsigned)dropped, (unsigned)torn);
        fprintf(f, "door received %llu accepted %llu heartbeats %llu invalid_accepted %llu\n",
                (unsigned long long)atomic_load(&ctl->st_received), (unsigned long long)atomic_load(&ctl->st_accepted),
                (unsigned long long)atomic_load(&ctl->st_hb), (unsigned long long)atomic_load(&ctl->st_invalid_accepted));
        for (r = 1; r < ENV_REASON_COUNT; r++)
            fprintf(f, "reject %s %llu slowest_cycles %llu\n", envelope_reason_name((env_reason)r),
                    (unsigned long long)atomic_load(&ctl->st_rejects[r]), (unsigned long long)atomic_load(&ctl->st_slowest_reject[r]));
        fprintf(f, "last sender pid %u uid %u\n", (unsigned)atomic_load(&ctl->st_last_sender_pid), (unsigned)atomic_load(&ctl->st_last_sender_uid));
        fprintf(f, "respawns %u final generation %u controller_dead %u\n", (unsigned)atomic_load(&ctl->respawns),
                (unsigned)atomic_load(&ctl->cur_gen), (unsigned)atomic_load(&ctl->controller_dead));
        fprintf(f, "ring writers salvaged (dead inside an append) %u\n", (unsigned)salvaged);
        fprintf(f, "ring writes refused after the ring was closed %u\n", (unsigned)atomic_load(&ctl->ring_late_refused));
        for (r = 0; r < KC_CL_COUNT; r++) fprintf(f, "classified %s %llu\n", kc_class_name((unsigned)r), (unsigned long long)atomic_load(&ctl->st_class[r]));
        fprintf(f, "applied although classified invalid %llu\n", (unsigned long long)atomic_load(&ctl->st_invalid_applied));
        if (fflush(f) != 0 || fsync(fileno(f)) != 0 || fclose(f) != 0) { if (!fail) fail = "writing the stats file failed"; }
    }
marker:
    {   /* the marker: written under a temporary name, checked, then renamed into place (Q5 item 9) */
        char mark[216];
        int bad = 0;
        snprintf(path, sizeof path, "%s/%s.%s", ctl->rundir, ctl->run_id, fail ? "failed" : "done");
        snprintf(mark, sizeof mark, "%s.part", path);
        f = fopen(mark, "w");
        if (f) {
            if (fprintf(f, "%s\n", fail ? fail : "ok") < 0) bad = 1;
            if (fflush(f) != 0 || fsync(fileno(f)) != 0 || fclose(f) != 0) bad = 1;
            if (!bad && rename(mark, path) != 0) bad = 1;
        } else bad = 1;
        if (bad && !fail) {                    /* the .done could not be made: say so with a .failed marker (best effort) */
            fail = "writing the done marker failed";
            snprintf(path, sizeof path, "%s/%s.failed", ctl->rundir, ctl->run_id);
            f = fopen(path, "w");
            if (f) { fprintf(f, "%s\n", fail); fflush(f); fsync(fileno(f)); fclose(f); }
        }
    }
    if (fail) fprintf(stderr, "logd: %s\n", fail);

    free(out);
    return fail ? 1 : 0;
}
