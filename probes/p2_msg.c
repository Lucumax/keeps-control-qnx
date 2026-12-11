/* Probe 2: two processes, MsgSend/MsgReceive/MsgReply. Server in the parent, client spawned as a second process. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#define NAME "kc_probe2"
#define N 1000
extern char **environ;
typedef struct { struct _pulse hdr; uint32_t v; } kcmsg_t;

static int client(void) {
    int coid = name_open(NAME, 0);
    if (coid == -1) { perror("name_open"); return 1; }
    for (uint32_t i = 0; i < N; i++) {
        kcmsg_t m; uint32_t r = 0;
        memset(&m, 0, sizeof m); m.hdr.type = _IO_MAX + 1; m.v = i;
        if (MsgSend(coid, &m, sizeof m, &r, sizeof r) == -1) { perror("MsgSend"); return 1; }
        if (r != i + 7) { printf("client: wrong reply %u for %u\n", r, i); return 1; }
    }
    name_close(coid);
    return 0;
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "client")) return client();
    name_attach_t *a = name_attach(NULL, NAME, 0);
    if (!a) { perror("name_attach"); return 1; }
    char *av[] = { argv[0], "client", NULL }; pid_t pid;
    int e = posix_spawn(&pid, argv[0], NULL, NULL, av, environ);
    if (e) { printf("posix_spawn: %s\n", strerror(e)); return 1; }
    uint32_t got = 0, wrongpid = 0;
    while (got < N) {
        union { kcmsg_t m; struct _pulse p; char raw[256]; } b; struct _msg_info info;
        int r = MsgReceive(a->chid, &b, sizeof b, &info);
        if (r == -1) { perror("MsgReceive"); return 1; }
        if (r == 0) { if (b.p.code == _PULSE_CODE_DISCONNECT) ConnectDetach(b.p.scoid); continue; }
        if (b.m.hdr.type == _IO_CONNECT) { MsgReply(r, EOK, NULL, 0); continue; }
        if (b.m.hdr.type <= _IO_MAX) { MsgError(r, ENOSYS); continue; }
        if (info.pid != pid) wrongpid++;
        uint32_t v = b.m.v + 7; MsgReply(r, EOK, &v, sizeof v); got++;
    }
    int st; waitpid(pid, &st, 0); name_detach(a, 0);
    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0 && wrongpid == 0;
    printf("PROBE 2 %s: %u messages from pid %d to pid %d, client exit %d, wrong sender pid %u\n", ok ? "GO" : "DROP", got, (int)pid, (int)getpid(), WEXITSTATUS(st), wrongpid);
    return !ok;
}
