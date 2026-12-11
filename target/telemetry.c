/* telemetry: the guest's 10 Hz state stream for the host page (SPEC sections 6 and 9, probe 9).
 * QNX 8.0 only.  Not scored, not on the critical path: priority 30, below every trusted thread of the loop.
 *
 * A tiny HTTP/1.1 server on one TCP port.  Any GET returns a never-ending response of JSON lines in the
 * format view/js/live.js reads: a header line, then every 100 ms one "commit" sample (the controller's
 * latest published plant state, mirrored in the control block) and every ring event as it appears.  The
 * samples come from the guest only.  One client at a time; a second connection waits.
 *
 *   telemetry [PORT]        default 5555 */
#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include "kc_qnx.h"

static kc_ctl_t *ctl;
static kc_ring_t ring;

static int send_all(int fd, const char *b, size_t n)
{
    while (n) {
        ssize_t w = send(fd, b, n, 0);
        if (w <= 0) return -1;
        b += w; n -= (size_t)w;
    }
    return 0;
}

static double rd_d(const uint8_t *p) { double d; memcpy(&d, p, 8); return d; }

/* One client.  Returns when it goes away or the run is over. */
static void stream(int fd)
{
    char buf[1024], line[1536];
    static char hline[6144];                                /* the header carries the whole plan (Q6 item 9) */
    uint32_t seen = 0;
    uint64_t t0, cps = ctl->cps;
    double sc[12];
    int i, n, after_done = 0;
    const uint8_t *h = ring.base;

    n = (int)recv(fd, buf, sizeof buf - 1, 0);              /* the request; one resource is served */
    if (n < 4 || memcmp(buf, "GET ", 4) != 0) {
        const char *bad = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
        send_all(fd, bad, strlen(bad));
        return;
    }
    {
        const char *ok = "HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson\r\nAccess-Control-Allow-Origin: *\r\n"
                         "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
        if (send_all(fd, ok, strlen(ok))) return;
    }
    while ((t0 = atomic_load_explicit(&ctl->t0, memory_order_acquire)) == 0) kc_sleep_ms(20);
    for (i = 0; i < 12; i++) sc[i] = rd_d(h + H_SCENE + 8 * i);
    n = snprintf(hline, sizeof hline,
        "{\"type\":\"header\",\"run_id\":\"%s\",\"label\":\"%s; telemetry 10 Hz\",\"period_ms\":100,\"stale_ms\":%u,"
        "\"total_releases\":%u,\"goal\":[%.6f,%.6f],\"scene\":{\"L1\":%.3f,\"L2\":%.3f,\"w\":%.3f,"
        "\"box\":[%.3f,%.3f,%.3f,%.3f],\"jmin\":[%.3f,%.3f],\"jmax\":[%.3f,%.3f],\"aMax\":%.3f},\"plan\":%s}\n",
        ctl->run_id, (const char *)(h + H_LABEL), (unsigned)KC_STALE_MS, (unsigned)ctl->total_releases,
        (double)(int32_t)*(const uint32_t *)(h + H_GOAL) * 1e-6, (double)(int32_t)*(const uint32_t *)(h + H_GOAL + 4) * 1e-6,
        sc[0], sc[1], sc[2], sc[3], sc[4], sc[5], sc[6], sc[7], sc[9], sc[8], sc[10], sc[11], ctl->plan_json);
    if (n < 0 || (size_t)n >= sizeof hline || send_all(fd, hline, (size_t)n)) return;
    for (;;) {
        uint32_t cnt = atomic_load(ring.n), id, mode;
        uint64_t st;
        if (cnt > ring.cap) cnt = ring.cap;
        for (; seen < cnt; seen++) {                         /* ring events since the last pass */
            const uint8_t *r = ring.recs + (size_t)seen * RING_REC_SIZE;
            uint64_t stamp;
            uint32_t code, a, b;
            if (r[4] == 0xFF) break;                         /* reserved, not complete yet: try again next pass */
            if (r[4] != REC_EVENT) continue;
            memcpy(&code, r, 4); memcpy(&stamp, r + 8, 8); memcpy(&a, r + 16, 4); memcpy(&b, r + 20, 4);
            n = snprintf(line, sizeof line, "{\"type\":\"event\",\"code\":%u,\"t\":%.6f,\"a\":%u,\"b\":%u}\n",
                         (unsigned)code, (double)((int64_t)(stamp - t0)) / (double)cps, (unsigned)a, (unsigned)b);
            if (send_all(fd, line, (size_t)n)) return;
        }
        id = atomic_load_explicit(&ctl->last_id, memory_order_relaxed);
        st = atomic_load_explicit(&ctl->last_stamp, memory_order_relaxed);
        mode = atomic_load_explicit(&ctl->mode, memory_order_relaxed);
        if (st) {
            n = snprintf(line, sizeof line,
                "{\"type\":\"commit\",\"id\":%u,\"t\":%.6f,\"gen\":%u,\"mode\":%u,\"src\":%u,\"th\":[%.6f,%.6f],\"om\":[%.4f,%.4f],\"out\":[0,0]}\n",
                (unsigned)id, (double)((int64_t)(st - t0)) / (double)cps, (unsigned)atomic_load(&ctl->cur_gen), (unsigned)mode,
                (unsigned)atomic_load(&ctl->cur_gen),
                (double)atomic_load_explicit(&ctl->th_urad[0], memory_order_relaxed) * 1e-6,
                (double)atomic_load_explicit(&ctl->th_urad[1], memory_order_relaxed) * 1e-6,
                (double)atomic_load_explicit(&ctl->om_1e4[0], memory_order_relaxed) * 1e-4,
                (double)atomic_load_explicit(&ctl->om_1e4[1], memory_order_relaxed) * 1e-4);
            if (send_all(fd, line, (size_t)n)) return;
        }
        if (atomic_load_explicit(&ctl->done, memory_order_acquire)) { if (++after_done > 3) return; }
        kc_sleep_ms(100);
    }
}

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : 5555, ls, one = 1, rc;
    struct sockaddr_in sa;
    void *rb;

    ctl = (kc_ctl_t *)kc_shm_map(KC_SHM_CTL, sizeof(kc_ctl_t), 0, 1);
    rb = kc_shm_map(KC_SHM_RING, RING_HDR_SIZE, 0, 0);
    if (!ctl || !rb) { perror("telemetry: map shared objects"); return 1; }
    {
        uint32_t cap = *(uint32_t *)((uint8_t *)rb + H_CAP);
        munmap(rb, RING_HDR_SIZE);
        rb = kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 0, 0);
        if (!rb) { perror("telemetry: map ring"); return 1; }
    }
    kc_ring_attach(&ring, rb);
    if (kc_ring_gate(&ring, ctl) != 0) { fprintf(stderr, "telemetry: no free slot in the ring writer table\n"); return 1; }
    signal(SIGPIPE, SIG_IGN);
    atomic_store(&ctl->tele_pid, (uint32_t)getpid());
    rc = kc_set_fifo(KC_PRIO_TELEMETRY);
    if (rc) fprintf(stderr, "telemetry: priority %d: %s\n", KC_PRIO_TELEMETRY, strerror(rc));

    ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls == -1) { perror("telemetry: socket"); return 1; }
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 2)) { perror("telemetry: bind/listen"); return 1; }
    fprintf(stderr, "telemetry: listening on port %d\n", port);
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd == -1) { if (errno == EINTR) continue; perror("telemetry: accept"); return 1; }
        stream(fd);
        close(fd);
        if (atomic_load_explicit(&ctl->done, memory_order_acquire) && atomic_load_explicit(&ctl->shutdown, memory_order_acquire)) return 0;
    }
}
