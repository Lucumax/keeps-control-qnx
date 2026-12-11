/* ingress.h: the portable ingress adapter in front of envelope_check()
 * (SPEC section 6.1 items 2 and 3, R1 finding 8).  Portable C11, no OS calls.
 *
 * The QNX `io_write` handler will call ingress_write() with what the kernel
 * gives it: the sender's pid and generation from the message info, the length
 * the client declared, and a function that copies bytes out of the message
 * (resmgr_msgread() there, a memcpy in tests).  The adapter:
 *   1. reads at most INGRESS_READ_CAP (64) bytes, whatever the declared length, and
 *      compares the declared length with the bytes actually read: a declared length
 *      over the cap, a short read, or a read that over-delivers is FORMAT (R2), never
 *      forwarded as a shorter message that happens to be valid;
 *   2. checks the sender: only the registered planner pid passes (SENDER), and
 *      only while its generation is the current one (STALE_GEN); a rejected
 *      sender does not spend a token;
 *   3. hands the bytes and the TRUE declared length to envelope_check(), which
 *      takes the token bucket first and rejects a length other than a command
 *      (so an oversized write is FORMAT without any byte past 64 being read).
 * It counts the rejects it decides itself in the envelope's counters.
 *
 * Test-only mutants (compile flags; never in a shipped build):
 *   INGRESS_MUTANT_NO_SENDER_CHECK   skips step 2
 *   INGRESS_MUTANT_UNBOUNDED_READ    reads up to 4096 bytes in step 1
 *   INGRESS_MUTANT_SHORT_FORWARD     the R1 framing: forwards the bytes actually read
 */
#ifndef KC_INGRESS_H
#define KC_INGRESS_H

#include <stddef.h>
#include <stdint.h>
#include "envelope.h"

#ifdef __cplusplus
extern "C" {
#endif

#define INGRESS_READ_CAP ENV_MSG_MAX
/* the length handed to envelope_check() for a framing error: one no command has */
#define INGRESS_BAD_LEN (ENV_MSG_MAX + 1)

/* Copy up to `want` bytes of the client's message into dst; return how many
 * were copied (may be fewer). */
typedef size_t (*ingress_read_fn)(void *ctx, uint8_t *dst, size_t want);

typedef struct {
    envelope_t *env;
    uint32_t planner_pid;     /* the registered planner; 0 registers nobody */
} ingress_t;

void ingress_init(ingress_t *g, envelope_t *env, uint32_t planner_pid);
/* The supervisor respawned the planner under a new pid. */
void ingress_set_planner(ingress_t *g, uint32_t planner_pid);

env_reason ingress_write(ingress_t *g, uint32_t sender_pid, uint32_t sender_gen,
                         ingress_read_fn rd, void *ctx, size_t declared_len,
                         uint64_t now, env_cmd *out);

/* Convenience for callers that already hold the bytes.  `raw` need only be
 * valid for min(len, 64) bytes. */
env_reason ingress_write_buf(ingress_t *g, uint32_t sender_pid, uint32_t sender_gen,
                             const uint8_t *raw, size_t len, uint64_t now, env_cmd *out);

#ifdef __cplusplus
}
#endif
#endif
