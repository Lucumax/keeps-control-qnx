/* Probes 5 and 10: a real resmgr_attach() device; a second process under another uid write()s to it; the handler reads the sender's pid and uid from
 * the kernel.  Also asks for _NTO_CHF_FIXED_PRIORITY on the dispatch channel and reads the flag back. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#define DEV "/dev/arm/probe5"
#define CLIENT_UID 1000
static pid_t s_pid; static uid_t s_uid = (uid_t)-1; static size_t s_len; static char s_buf[65]; static int s_got;

static int io_write_h(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int st = iofunc_write_verify(ctp, msg, ocb, NULL); if (st != EOK) return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    size_t want = _IO_WRITE_GET_NBYTES(msg), n = want > 64 ? 64 : want;
    ssize_t r = resmgr_msgread(ctp, s_buf, n, sizeof msg->i); if (r < 0) return errno;
    struct _client_info ci; memset(&ci, 0, sizeof ci);
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) return errno;
    s_pid = ctp->info.pid; s_uid = ci.cred.euid; s_len = want; s_buf[r] = 0; s_got = 1;
    _IO_SET_WRITE_NBYTES(ctp, want); return _RESMGR_NPARTS(0);
}
int main(void) {
    int ch = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK);
    if (ch == -1) { perror("ChannelCreate"); return 1; }
    dispatch_t *d = dispatch_create_channel(ch, 0); if (!d) { perror("dispatch_create_channel"); return 1; }
    resmgr_attr_t ra; memset(&ra, 0, sizeof ra); ra.nparts_max = 1; ra.msg_max_size = 2048;
    resmgr_connect_funcs_t cf; resmgr_io_funcs_t iof; iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof); iof.write = io_write_h;
    iofunc_attr_t at; iofunc_attr_init(&at, S_IFNAM | 0622, 0, 0);
    if (resmgr_attach(d, &ra, DEV, _FTYPE_ANY, 0, &cf, &iof, &at) == -1) { perror("resmgr_attach"); return 1; }
    int self = ConnectAttach(0, 0, ch, _NTO_SIDE_CHANNEL, 0); struct _server_info si; memset(&si, 0, sizeof si);
    int rb = ConnectServerInfo(0, self, &si); int fixed = rb != -1 && (si.flags & _NTO_CHF_FIXED_PRIORITY);
    printf("channel flags read back 0x%x; PROBE 10 %s\n", rb == -1 ? 0u : (unsigned)si.flags, fixed ? "GO" : "NOT SHOWN");
    fflush(stdout);
    pid_t pid = fork(); if (pid == -1) { perror("fork"); return 1; }
    if (pid == 0) {
        if (setgid(CLIENT_UID) || setuid(CLIENT_UID)) { perror("setuid"); _exit(3); }
        int fd = open(DEV, O_WRONLY); if (fd == -1) { perror("client open"); _exit(4); }
        ssize_t w = write(fd, "hello from the planner", 22); if (w != 22) { perror("client write"); _exit(5); } _exit(0);
    }
    dispatch_context_t *c = dispatch_context_alloc(d);
    while (!s_got) { if (!(c = dispatch_block(c))) { perror("dispatch_block"); return 1; } dispatch_handler(c); int st; if (!s_got && waitpid(pid, &st, WNOHANG) == pid) { printf("client exited early: %d\n", WEXITSTATUS(st)); break; } }
    int ok = s_got && s_pid == pid && s_uid == CLIENT_UID && s_len == 22 && !strcmp(s_buf, "hello from the planner");
    printf("PROBE 5 %s: handler pid %d got \"%s\" (%zu bytes) from pid %d (spawned %d) uid %d\n", ok ? "GO" : "DROP", (int)getpid(), s_buf, s_len, (int)s_pid, (int)pid, (int)s_uid);
    return !ok;
}
