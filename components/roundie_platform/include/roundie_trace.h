#pragma once

/* Trace points for performance audits (docs/performance-tracing.md).
 *
 * Only a diagnostic build (-DROUNDIE_TRACE=ON) defines ROUNDIE_TRACE; there
 * each mark is a SEGGER SystemView user event (tools/trace/component). In
 * every other build, firmware, CI and desktop, the macros expand to nothing
 * and generate no code. */

#include <stdint.h>

/* Mark identifiers, as they appear in a trace (SystemView "user" events). */
enum {
    ROUNDIE_TRACE_STEP = 1,        /* the executor's roundie_elf_step() */
    ROUNDIE_TRACE_CALLBACK = 2,    /* one native on_event() call */
    ROUNDIE_TRACE_MOTION_LOCK = 3, /* motion4 update: its critical section */
    ROUNDIE_TRACE_MOTION_READ = 4, /* the sampler's sensor read */
    ROUNDIE_TRACE_CALIBRATE = 5,   /* an empty mark pair, for its own cost */
};

#ifdef ROUNDIE_TRACE
void roundie_trace_begin(uint32_t mark);
void roundie_trace_end(uint32_t mark);
int roundie_trace_recording(void); /* 1 while the host records */
#define ROUNDIE_TRACE_BEGIN(mark) roundie_trace_begin(mark)
#define ROUNDIE_TRACE_END(mark) roundie_trace_end(mark)
#else
#define ROUNDIE_TRACE_BEGIN(mark) ((void)0)
#define ROUNDIE_TRACE_END(mark) ((void)0)
#endif
