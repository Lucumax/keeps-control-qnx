/* envelope_rm: the resource manager at /dev/arm/cmd, the only door to the controller
 * (SPEC section 6, 6.1 items 1 to 3).  QNX 8.0 only.
 *
 *   - resmgr_attach() on a dispatch channel created with _NTO_CHF_FIXED_PRIORITY, so the handler
 *     runs at its own priority and never at the client's;
 *   - the io_write handler reads at most 64 bytes with resmgr_msgread() and calls ingress_write()
 *     (the portable adapter): the token bucket first, then format ... keep-out;
 *   - the sender's pid and uid come from the kernel (resmgr context info and ConnectClientInfo),
 *     never from the message;
 *   - an accepted command is published to the controller through the seqlock mailbox;
 *   - an 8-byte write with the heartbeat magic from the registered planner is the heartbeat.
 * The handler never blocks on the planner and does no file I/O. */
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include "door.h"

static door_t door;
static kc_ctl_t *ctl;

typedef struct { resmgr_context_t *ctp; size_t off; } rd_ctx;

static size_t rd_msg(void *c, uint8_t *dst, size_t want)
{
    rd_ctx *r = (rd_ctx *)c;
    ssize_t n = resmgr_msgread(r->ctp, dst, want, r->off);
    return n < 0 ? 0 : (size_t)n;
}

static int io_write_h(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int st = iofunc_write_verify(ctp, msg, ocb, NULL);
    size_t want;
    struct _client_info ci;
    uint32_t pid, uid;
    uint64_t now = kc_now();
    rd_ctx rc;
    env_reason r = ENV_OK;
    int flood_src;

    if (st != EOK) return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    want = _IO_WRITE_GET_NBYTES(msg);

    /* who is calling: the kernel says (SPEC 6.1 item 3) */
    pid = (uint32_t)ctp->info.pid;
    memset(&ci, 0, sizeof ci);
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) return errno;
    uid = (uint32_t)ci.cred.euid;
    atomic_store_explicit(&ctl->st_last_sender_pid, pid, memory_order_relaxed);
    atomic_store_explicit(&ctl->st_last_sender_uid, uid, memory_order_relaxed);
    /* the planner's flood threads are every thread but its first (tid 1): the kernel names the thread */
    flood_src = ctp->info.tid > 1;

    rc.ctp = ctp; rc.off = sizeof msg->i;

    switch (door_message(&door, pid, uid, flood_src, rd_msg, &rc, want, now, &r)) {
    case DOOR_MSG_ROGUE_HEARTBEAT:
        _IO_SET_WRITE_NBYTES(ctp, 0);
        return EACCES;
    case DOOR_MSG_HEARTBEAT:
        _IO_SET_WRITE_NBYTES(ctp, want);
        return _RESMGR_NPARTS(0);
    default:
        break;
    }
    if (r != ENV_OK) {
        return (r == ENV_SENDER || r == ENV_STALE_GEN) ? EACCES : EINVAL;
    }
    _IO_SET_WRITE_NBYTES(ctp, want);
    return _RESMGR_NPARTS(0);
}

int main(void)
{
    int ch, rc;
    dispatch_t *d;
    dispatch_context_t *c;
    resmgr_attr_t ra;
    resmgr_connect_funcs_t cf;
    resmgr_io_funcs_t iof;
    iofunc_attr_t at;
    mbox_t *mb;
    static kc_ring_t ring;
    void *rb;
    struct _server_info si;
    int self;

    ctl = (kc_ctl_t *)kc_shm_map(KC_SHM_CTL, sizeof(kc_ctl_t), 0, 1);
    mb = (mbox_t *)kc_shm_map(KC_SHM_MBOX, sizeof(mbox_t), 0, 1);
    rb = kc_shm_map(KC_SHM_RING, RING_HDR_SIZE, 0, 1);
    if (!ctl || !mb || !rb) { perror("envelope_rm: map shared objects"); return 1; }
    {   /* the ring needs its capacity to map the records */
        uint32_t cap = *(uint32_t *)((uint8_t *)rb + H_CAP);
        munmap(rb, RING_HDR_SIZE);
        rb = kc_shm_map(KC_SHM_RING, kc_ring_bytes(cap), 0, 1);
        if (!rb) { perror("envelope_rm: map ring"); return 1; }
    }
    kc_ring_attach(&ring, rb);
    if (kc_ring_gate(&ring, ctl) != 0) { fprintf(stderr, "envelope_rm: no free slot in the ring writer table\n"); return 1; }
    door_init(&door, ctl, mb, &ring);

    if (mlockall(MCL_CURRENT | MCL_FUTURE)) perror("envelope_rm: mlockall (continuing)");
    rc = kc_set_fifo(KC_PRIO_RM);
    if (rc) fprintf(stderr, "envelope_rm: priority %d: %s\n", KC_PRIO_RM, strerror(rc));

    ch = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK);
    if (ch == -1) { perror("ChannelCreate"); return 1; }
    d = dispatch_create_channel(ch, 0);
    if (!d) { perror("dispatch_create_channel"); return 1; }
    memset(&ra, 0, sizeof ra);
    ra.nparts_max = 1; ra.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.write = io_write_h;
    iofunc_attr_init(&at, S_IFNAM | 0666, 0, 0);
    if (resmgr_attach(d, &ra, KC_DEV_CMD, _FTYPE_ANY, 0, &cf, &iof, &at) == -1) { perror("resmgr_attach"); return 1; }

    /* probe 10: read the dispatch channel's flag back (private note, not a measurement) */
    memset(&si, 0, sizeof si);
    self = ConnectAttach(0, 0, ch, _NTO_SIDE_CHANNEL, 0);
    if (self != -1 && ConnectServerInfo(0, self, &si) != -1)
        fprintf(stderr, "envelope_rm: channel flags 0x%x fixed-priority %s\n", (unsigned)si.flags,
                (si.flags & _NTO_CHF_FIXED_PRIORITY) ? "yes" : "not shown by ConnectServerInfo (read it with: pidin -p envelope_rm ch)");

    atomic_store(&ctl->rm_pid, (uint32_t)getpid());
    atomic_store(&ctl->rm_ready, 1u);

    c = dispatch_context_alloc(d);
    for (;;) {
        if (!(c = dispatch_block(c))) { perror("dispatch_block"); return 1; }
        dispatch_handler(c);                 /* logd sends SIGTERM after it has copied the evidence */
    }
}
