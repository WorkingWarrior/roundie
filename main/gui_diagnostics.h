#pragma once
#include <stdbool.h>
#include <stdint.h>

/* GUI-owned per-iteration counters. No ISR locks, allocations or logging. */
typedef struct {
    uint64_t flushes;
    uint64_t done;
    uint64_t pixels;
    uint64_t submit_us;
    uint64_t dma_us;
    uint64_t wait_us;
    uint64_t render_us;
    uint64_t invalidations;
    uint64_t invalid_pixels;
    uint64_t full_invalidations;
    uint32_t dma_max_us;
    uint32_t submit_max_us;
    uint32_t wait_max_us;
    uint64_t swap_us;
    uint64_t driver_us;
    uint64_t layout_us; /* Refresh start to render start: layout + dirty-area work. */
    uint64_t carry_done; /* Completion consumed in a later GUI iteration. */
    uint64_t last_submit_id;
    uint64_t last_done_id;
    uint64_t submit_driver_max_us;
    uint64_t submit_swap_max_us;
    /* Scaled panels only (docs/display-rendering.md); zero on the direct path. */
    uint64_t scale_us;      /* canvas strip to panel chunk, byte swap included */
    uint64_t scaled_pixels; /* panel pixels queued */
    uint64_t chunks;        /* panel transfers queued */
} roundie_gui_work_t;

unsigned roundie_gui_batch(void);
/* GUI task only: true while a bounded full-frame benchmark wants invalidation. */
bool roundie_gui_bench_due(void);    /* active and invalidating */
bool roundie_gui_bench_active(void); /* also a passive one */

/* Experiment counters since boot (experiments/perf); the GUI updates them. */
typedef struct {
    uint32_t presents;        /* ABI 4 view frames shown */
    uint32_t render_overlaps; /* renders started while a view copy ran */
    uint32_t refreshes;       /* coherence: refreshes holding test colours */
    uint32_t mixed;           /* ... with both frame colours */
    uint32_t foreign;         /* ... with a colour no presented area has */
    uint32_t stale;           /* ... with old content in an untouched part */
} roundie_gui_exp_t;
void roundie_gui_exp_update(const roundie_gui_exp_t *value);
/* E5b.1: wakes the GUI task when a benchmark starts; it waits for events. */
void roundie_gui_set_wake(void (*wake)(void));
void roundie_gui_record(int64_t at_us, uint32_t pump_us, uint32_t handler_us,
    uint32_t wake_us, uint32_t before, uint32_t after, uint32_t applied,
    const roundie_gui_work_t *work, uint32_t errors, uint32_t isr_done);
/* Existing worker; bounded RP1 reply. BATCH 4/12 is volatile and idle-only. */
bool roundie_gui_command(const char *operation, const char *id, int parsed);
