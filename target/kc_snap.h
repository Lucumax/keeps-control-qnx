/* kc_snap.h: the plan snapshot (Q8 item 3).  Portable POSIX, no QNX header, so the host tests run the real code.
 *
 * The launcher (root) writes the plan it LOADED into a directory that is owned by root and NOT writable by anybody else (mode 0755: the
 * planner can read it, cannot create, rename, replace or delete anything in it).  The file is created with O_CREAT|O_EXCL|O_NOFOLLOW, so
 * nothing that was there first (a symlink, a file owned by somebody else) is ever written through or taken over.  The sha256 of the bytes
 * goes into the control block and onto the planner's command line; whoever loads the snapshot refuses a file that is not a regular
 * file owned by root and not writable by group or others, or whose bytes do not hash to that value.  `owner` is 0 on the target; the host
 * tests pass their own uid. */
#ifndef KC_SNAP_H
#define KC_SNAP_H

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "kc_plan.h"
#include "sha256.h"

#define KC_SNAP_DIR "/data/kc/plans"

static inline int kc_snap_fail(char *why, size_t n, const char *fmt, const char *a)
{
    if (why && n) snprintf(why, n, fmt, a ? a : "");
    return -1;
}

/* The directory must be a real directory (not a symlink), owned by `owner`, writable by nobody else, readable and searchable by others. */
static inline int kc_snap_dir_ok(const char *dir, uid_t owner, char *why, size_t wn)
{
    struct stat st;
    if (lstat(dir, &st) != 0) return kc_snap_fail(why, wn, "plan directory %s cannot be examined", dir);
    if (!S_ISDIR(st.st_mode)) return kc_snap_fail(why, wn, "plan directory %s is not a directory (a symlink or a file)", dir);
    if (st.st_uid != owner) return kc_snap_fail(why, wn, "plan directory %s has the wrong owner", dir);
    if (st.st_mode & 0022) return kc_snap_fail(why, wn, "plan directory %s is writable by group or others", dir);
    if ((st.st_mode & 0005) != 0005) return kc_snap_fail(why, wn, "plan directory %s is not readable by the planner", dir);
    return 0;
}

/* Create the directory if it is not there (mode 0755 whatever the umask), then check it. */
static inline int kc_snap_prepare_dir(const char *dir, uid_t owner, char *why, size_t wn)
{
    if (mkdir(dir, 0755) == 0) { if (chmod(dir, 0755) != 0) return kc_snap_fail(why, wn, "plan directory %s: chmod failed", dir); }
    else if (errno != EEXIST) return kc_snap_fail(why, wn, "plan directory %s cannot be created", dir);
    return kc_snap_dir_ok(dir, owner, why, wn);
}

static inline void kc_snap_sha(const void *data, size_t n, uint8_t out[32])
{
    kc_sha256_t s;
    kc_sha256_init(&s);
    kc_sha256_update(&s, data, n);
    kc_sha256_final(&s, out);
}

/* Write the snapshot of `p` as DIR/RUNID.plan.  Returns 0 and fills `path` and `sha` (the sha256 of the bytes written), or -1 with `why`. */
static inline int kc_snap_write(const char *dir, const char *run_id, const kc_plan *p, uid_t owner, char *path, size_t pn, uint8_t sha[32], char *why, size_t wn)
{
    struct stat st;
    char text[8192];
    size_t tl = 0, done = 0;
    int fd, i;
    if (!run_id[0] || strchr(run_id, '/') || !strcmp(run_id, ".") || !strcmp(run_id, "..")) return kc_snap_fail(why, wn, "run id %s cannot name a file", run_id);
    if (kc_snap_dir_ok(dir, owner, why, wn) != 0) return -1;
    if (snprintf(path, pn, "%s/%s.plan", dir, run_id) >= (int)pn) return kc_snap_fail(why, wn, "plan path for %s is too long", run_id);
    /* what is there already: a regular file of the owner (an earlier run with this run id) is removed; anything else is refused, never written through */
    if (lstat(path, &st) == 0) {
        if (!S_ISREG(st.st_mode) || st.st_uid != owner) return kc_snap_fail(why, wn, "%s exists and is not a regular file of the owner: refused", path);
        if (unlink(path) != 0) return kc_snap_fail(why, wn, "%s cannot be removed", path);
    }
    for (i = 0; i < p->n; i++) {
        int w = snprintf(text + tl, sizeof text - tl, "%s %.17g %.17g %.17g %.17g %.17g\n", p->wp[i].name, p->wp[i].th[0], p->wp[i].th[1], p->wp[i].vel, p->wp[i].acc, p->wp[i].dur_s);
        if (w < 0 || (size_t)w >= sizeof text - tl) return kc_snap_fail(why, wn, "plan text for %s is too long", run_id);
        tl += (size_t)w;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd == -1) return kc_snap_fail(why, wn, "%s cannot be created exclusively", path);
    while (done < tl) {
        ssize_t w = write(fd, text + done, tl - done);
        if (w <= 0) { close(fd); unlink(path); return kc_snap_fail(why, wn, "%s: write failed", path); }
        done += (size_t)w;
    }
    if (fchmod(fd, 0644) != 0 || fsync(fd) != 0 || close(fd) != 0) { unlink(path); return kc_snap_fail(why, wn, "%s: could not be finished", path); }
    kc_snap_sha(text, tl, sha);
    return 0;
}

/* Load a snapshot: a regular file (not through a symlink) owned by `owner`, not writable by group or others, whose bytes hash to want_sha
 * (when given), and which parses as a plan.  Returns 0 or -1 with `why`. */
static inline int kc_snap_load(kc_plan *p, const char *path, uid_t owner, const uint8_t *want_sha, char *why, size_t wn)
{
    static char buf[65536];
    struct stat st;
    size_t n = 0;
    uint8_t sha[32];
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd == -1) return kc_snap_fail(why, wn, "%s cannot be opened (a symlink, or missing)", path);
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return kc_snap_fail(why, wn, "%s is not a regular file", path); }
    if (st.st_uid != owner) { close(fd); return kc_snap_fail(why, wn, "%s has the wrong owner", path); }
    if (st.st_mode & 0022) { close(fd); return kc_snap_fail(why, wn, "%s is writable by group or others", path); }
    for (;;) {
        ssize_t r = read(fd, buf + n, sizeof buf - n);
        if (r < 0) { close(fd); return kc_snap_fail(why, wn, "%s: read failed", path); }
        if (r == 0) break;
        n += (size_t)r;
        if (n == sizeof buf) { close(fd); return kc_snap_fail(why, wn, "%s is too long", path); }
    }
    close(fd);
    kc_snap_sha(buf, n, sha);
    if (want_sha && memcmp(sha, want_sha, 32) != 0) return kc_snap_fail(why, wn, "%s is not the snapshot the launcher wrote (its bytes changed)", path);
    if (kc_plan_parse(p, buf, n) != 0) return kc_snap_fail(why, wn, "%s is not a plan", path);
    return 0;
}

static inline void kc_snap_hex(const uint8_t sha[32], char out[65])
{
    int i;
    for (i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", sha[i]);
}

static inline int kc_snap_unhex(const char *s, uint8_t sha[32])
{
    int i;
    if (strlen(s) != 64) return -1;
    for (i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1;
        sha[i] = (uint8_t)v;
    }
    return 0;
}

#endif
