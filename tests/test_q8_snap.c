#define _GNU_SOURCE
/* T16 (Q8 item 3): the plan snapshot, real target/kc_snap.h on the host (HOST SIMULATION: the owner is this process's uid; on the guest it is
 * root and the planner is another uid, which T3 covers).  The directory must be a real directory of the owner, writable by nobody else; the
 * file is created with O_EXCL|O_NOFOLLOW; a symlink or a file of somebody else is never written through; a loader refuses a file that is
 * writable by others, a symlink, another owner, or bytes that do not hash to the recorded value. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "kc_snap.h"

static int checks, failed;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; printf("  FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

static void put(const char *path, const char *text) { FILE *f = fopen(path, "w"); fputs(text, f); fclose(f); }
static int exists(const char *p) { struct stat st; return lstat(p, &st) == 0; }

int main(void)
{
    char base[] = "t16_dir_XXXXXX", dir[96], path[160], why[160], file[160], victim[160];
    uint8_t sha[32], sha2[32];
    kc_plan p, q;
    uid_t me = geteuid();
    struct stat st;
    printf("T16: plan snapshot (HOST SIMULATION, real kc_snap.h)\n");
    if (!mkdtemp(base)) { perror("mkdtemp"); return 2; }
    snprintf(dir, sizeof dir, "%s/plans", base);
    kc_plan_builtin(&p);

    CHECK(kc_snap_prepare_dir(dir, me, why, sizeof why) == 0 && stat(dir, &st) == 0 && (st.st_mode & 0777) == 0755, "the directory is created with mode 0755 whatever the umask");
    CHECK(kc_snap_write(dir, "R1", &p, me, path, sizeof path, sha, why, sizeof why) == 0 && exists(path), "a snapshot is written");
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0644 && st.st_uid == me, "the file is 0644 and the owner's");
    CHECK(kc_snap_load(&q, path, me, sha, why, sizeof why) == 0 && q.n == p.n && q.wp[1].th[0] == p.wp[1].th[0] && kc_plan_fingerprint(&p, 0, "-", 0, 0) == kc_plan_fingerprint(&q, 0, "-", 0, 0),
          "it loads back to the same plan with the recorded sha256");
    kc_snap_hex(sha, why);
    CHECK(kc_snap_unhex(why, sha2) == 0 && !memcmp(sha, sha2, 32), "the hash survives hex and back (the planner's command line)");

    /* the directory checks */
    chmod(dir, 0777);
    CHECK(kc_snap_dir_ok(dir, me, why, sizeof why) == -1 && strstr(why, "writable"), "a directory writable by others is refused");
    CHECK(kc_snap_write(dir, "R2", &p, me, path, sizeof path, sha2, why, sizeof why) == -1, "...and no snapshot is written into it");
    snprintf(file, sizeof file, "%s/R2.plan", dir);
    CHECK(!exists(file), "...R2.plan does not exist");
    chmod(dir, 0775);
    CHECK(kc_snap_dir_ok(dir, me, why, sizeof why) == -1, "a directory writable by the group is refused");
    chmod(dir, 0750);
    CHECK(kc_snap_dir_ok(dir, me, why, sizeof why) == -1 && strstr(why, "readable"), "a directory the planner could not read is refused");
    chmod(dir, 0755);
    CHECK(kc_snap_dir_ok(dir, me + 1, why, sizeof why) == -1 && strstr(why, "owner"), "a directory of another owner is refused");
    snprintf(file, sizeof file, "%s/link", base);
    if (symlink(dir, file)) {}
    CHECK(kc_snap_dir_ok(file, me, why, sizeof why) == -1 && strstr(why, "not a directory"), "a symlink to the directory is refused (lstat, not stat)");
    CHECK(kc_snap_prepare_dir(file, me, why, sizeof why) == -1, "...also by prepare");

    /* a pre-created symlink at the snapshot's path: never written through */
    snprintf(victim, sizeof victim, "%s/victim.txt", base);
    put(victim, "important\n");
    snprintf(file, sizeof file, "%s/R3.plan", dir);
    if (symlink(victim, file)) {}
    CHECK(kc_snap_write(dir, "R3", &p, me, path, sizeof path, sha2, why, sizeof why) == -1, "a pre-created symlink at the snapshot path refuses the run");
    {   char buf[32] = "";
        FILE *f = fopen(victim, "r"); if (f) { if (!fgets(buf, sizeof buf, f)) buf[0] = 0; fclose(f); }
        CHECK(!strcmp(buf, "important\n"), "the symlink's target was NOT written");
    }
    unlink(file);
    /* a pre-created regular file of the owner (an earlier run with this id) is replaced, not appended to */
    put(file, "garbage that is not a plan\n");
    CHECK(kc_snap_write(dir, "R3", &p, me, path, sizeof path, sha, why, sizeof why) == 0 && kc_snap_load(&q, path, me, sha, why, sizeof why) == 0, "an earlier file of the owner is replaced by a fresh one");
    /* a directory where the file should be */
    snprintf(file, sizeof file, "%s/R4.plan", dir);
    mkdir(file, 0755);
    CHECK(kc_snap_write(dir, "R4", &p, me, path, sizeof path, sha2, why, sizeof why) == -1, "a directory at the snapshot path refuses the run");
    CHECK(kc_snap_write(dir, "../R5", &p, me, path, sizeof path, sha2, why, sizeof why) == -1 && kc_snap_write(dir, "", &p, me, path, sizeof path, sha2, why, sizeof why) == -1, "a run id that is a path is refused");

    /* the loader */
    kc_snap_write(dir, "R6", &p, me, path, sizeof path, sha, why, sizeof why);
    CHECK(kc_snap_load(&q, path, me + 1, sha, why, sizeof why) == -1 && strstr(why, "owner"), "a snapshot of another owner is refused");
    chmod(path, 0664);
    CHECK(kc_snap_load(&q, path, me, sha, why, sizeof why) == -1 && strstr(why, "writable"), "a snapshot writable by the group is refused");
    chmod(path, 0644);
    put(path, "descent 0.1 0.1 0.8 6 1.6\n");           /* a change between generations (by whoever could): the bytes no longer hash to the recorded value */
    CHECK(kc_snap_load(&q, path, me, sha, why, sizeof why) == -1 && strstr(why, "changed"), "bytes that changed after the launcher wrote them are refused (the sha256)");
    CHECK(kc_snap_load(&q, path, me, NULL, why, sizeof why) == 0 && q.n == 1, "(without a hash it would have loaded the changed plan: the hash is what protects)");
    snprintf(file, sizeof file, "%s/via_link.plan", dir);
    if (symlink(path, file)) {}
    CHECK(kc_snap_load(&q, file, me, NULL, why, sizeof why) == -1, "a snapshot reached through a symlink is refused");
    CHECK(kc_snap_load(&q, "no_such_file", me, NULL, why, sizeof why) == -1, "a missing snapshot is refused");
    put(path, "bad\"name 0.1 0.1 0.8 6 1.6\n");
    CHECK(kc_snap_load(&q, path, me, NULL, why, sizeof why) == -1 && strstr(why, "not a plan"), "a snapshot that is not a plan is refused");

    {   char cmd[200];
        snprintf(cmd, sizeof cmd, "rm -rf %s", base);
        if (system(cmd)) {}
    }
    printf("T16: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
