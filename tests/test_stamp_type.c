/* Stamp type check (R2 finding 9).  COMPILE-ONLY: it is built, not run, for the
 * host AND for an LP64 target (x86_64-linux-gnu) where uint64_t is `unsigned long`
 * and ATOMIC_LLONG_LOCK_FREE says nothing about it.  The mailbox stamp must be the
 * type the lock-free macro describes, so the macro and the object cannot disagree.
 * (Whether the object really is lock-free is tested at run time, on the actual
 * object, by T5 and by hostsim at startup.) */
#include <stdatomic.h>
#include "seqlock.h"

#if MBOX_STAMP_BITS == 64
_Static_assert(sizeof(mbox_stamp_t) == 8, "64-bit stamp is 8 bytes");
_Static_assert(_Generic((mbox_stamp_t)0, unsigned long long: 1, default: 0),
               "a 64-bit stamp must be unsigned long long: ATOMIC_LLONG_LOCK_FREE describes long long, not uint64_t");
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "64-bit stamp chosen only when long long atomics are always lock-free");
#else
_Static_assert(sizeof(mbox_stamp_t) == 4, "32-bit stamp is 4 bytes");
_Static_assert(_Generic((mbox_stamp_t)0, unsigned int: 1, default: 0),
               "a 32-bit stamp must be unsigned int: ATOMIC_INT_LOCK_FREE describes int, not uint32_t");
#endif

int main(void) { return 0; }
