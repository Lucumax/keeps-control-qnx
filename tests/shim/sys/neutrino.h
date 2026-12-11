/* Host shim for tests (HOST SIMULATION): only what target/kc_qnx.h and target/door.h name, so the REAL door.h compiles and runs on the host.
 * Nothing here is QNX; the test supplies the clock. */
#ifndef KC_SHIM_NEUTRINO_H
#define KC_SHIM_NEUTRINO_H
#include <stdint.h>
#define RLIMIT_FREEMEM 1001
#define RLIMIT_NTHR 1002
#define RLIMIT_TIMERS_NP 1003
#define _NTO_TRACE_USERFIRST 0
#define _NTO_TRACE_INSERTUSRSTREVENT 1
extern uint64_t shim_cycles;
static inline uint64_t ClockCycles(void) { return shim_cycles; }
static inline void trace_logf(int a, const char *f, ...) { (void)a; (void)f; }
static inline int TraceEvent(int a, ...) { (void)a; return 0; }
struct shim_qtime { uint64_t cycles_per_sec; };
extern struct shim_qtime shim_qtime_v;
#define SYSPAGE_ENTRY(x) (&shim_##x##_v)
#endif
