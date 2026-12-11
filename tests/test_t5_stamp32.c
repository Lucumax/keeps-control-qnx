/* T5 stamp-width fallback (R1 finding 7): the 32-bit stamp with the publication
 * bound.  Compiled with -DKC_MBOX_FORCE_STAMP32 so it exercises the path a target
 * without a lock-free 64-bit atomic would take.  Host test, not QNX. */
#include <stdio.h>
#include <string.h>
#include "seqlock.h"

static int g_fail, g_checks;
#define CHECK(cond, msg) do { g_checks++; if (!(cond)) { g_fail++; printf("  FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

int main(void)
{
#if MBOX_STAMP_BITS != 32
    printf("T5-stamp32: built without KC_MBOX_FORCE_STAMP32: nothing to test\n");
    return 1;
#else
    mbox_t m;
    mbox_payload_t p, got;
    mbox_reader_t r;
    uint32_t s_before;
    printf("T5 stamp32 (host): 32-bit stamp, publications bounded per mailbox lifetime\n");
    mbox_init(&m);
    memset(&p, 0, sizeof p);
    p.gen = 1; p.stamp = 7;
    CHECK(sizeof m.stamp == 4, "the stamp is 32 bits");
    CHECK(mbox_lock_free(&m), "the 32-bit stamp and payload words are lock-free on this host");
    CHECK(2ull * MBOX_MAX_PUBLICATIONS < 0x100000000ull, "2 * max publications stays below 2^32: the even stamp never returns to an earlier value");
    p.seq = 1;
    CHECK(mbox_write(&m, &p) == 1 && atomic_load(&m.stamp) == 2u, "first publication: stamp 2");
    /* white box: pretend the mailbox is two publications from its lifetime bound */
    m.publications = MBOX_MAX_PUBLICATIONS - 2;
    atomic_store(&m.stamp, 2u * (MBOX_MAX_PUBLICATIONS - 2));
    p.seq = 2;
    CHECK(mbox_write(&m, &p) == 1, "publication MAX-1 is accepted");
    p.seq = 3;
    CHECK(mbox_write(&m, &p) == 1, "publication MAX is accepted");
    s_before = atomic_load(&m.stamp);
    CHECK(s_before == 2u * MBOX_MAX_PUBLICATIONS && (s_before & 1u) == 0u, "stamp after the last allowed publication is even and below 2^32");
    p.seq = 4;
    CHECK(mbox_write(&m, &p) == 0, "publication MAX+1 is refused");
    CHECK(atomic_load(&m.stamp) == s_before, "a refused publication leaves the stamp untouched (no odd stamp, no half-written record)");
    mbox_reader_init(&r);
    CHECK(mbox_poll(&r, &m, 10, 1, 1000, &got) == MBOX_FRESH && got.seq == 3, "readers still get the last published record");
    mbox_init(&m);
    p.seq = 9;
    CHECK(mbox_write(&m, &p) == 1 && m.publications == 1, "a new mailbox starts a new lifetime");
    printf("T5 stamp32: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
#endif
}
