#pragma once

#include <stdint.h>

/* Dispatch histograms of the regression gate v2 (docs/performance-tracing.md
 * section 10.9): 8 us linear bins up to 4088 us, then one overflow bin whose
 * exact maximum is kept in the summary. Diagnostic builds only
 * (CONFIG_ROUNDIE_DISPATCH_HISTOGRAM); pure logic, host-tested. */
#define ROUNDIE_DISPATCH_BIN_US 8U
#define ROUNDIE_DISPATCH_BINS 512U

typedef enum {
    ROUNDIE_DISPATCH_CALLBACK = 0, /* dispatcher and native call */
    ROUNDIE_DISPATCH_LATENCY = 1,  /* post to dispatch of queued events */
    ROUNDIE_DISPATCH_KINDS = 2,
} roundie_dispatch_kind_t;

typedef struct {
    uint32_t count;
    uint32_t max_us;
    uint64_t sum_us;
} roundie_dispatch_summary_t;

typedef struct {
    uint32_t instance;
    uint32_t first_callback_us; /* the instance's first callback; 0 before it */
    roundie_dispatch_summary_t summary[ROUNDIE_DISPATCH_KINDS];
    uint32_t bins[ROUNDIE_DISPATCH_KINDS][ROUNDIE_DISPATCH_BINS];
} roundie_dispatch_snapshot_t;

uint32_t roundie_dispatch_bin(uint32_t value_us);
/* Counts saturate at UINT32_MAX instead of wrapping. */
void roundie_dispatch_add(roundie_dispatch_summary_t *summary, uint32_t *bins, uint32_t value_us);
