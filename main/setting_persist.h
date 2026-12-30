#pragma once
/* A setting changed in RAM and written to Flash later by one task. The change
 * stays pending until a write succeeds, so an NVS error neither drops it nor
 * passes unnoticed (F3). */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define ROUNDIE_SETTING_RETRY_US 5000000

typedef struct {
    bool (*write)(void); /* stores the current value; false: not stored */
    atomic_bool dirty;
    atomic_bool fresh;   /* a change not yet tried */
    bool failed;         /* the last write failed; writer task only */
    int64_t retry_at_us; /* writer task only */
} roundie_setting_t;

typedef enum {
    ROUNDIE_SETTING_STORED,   /* nothing is pending */
    ROUNDIE_SETTING_FAILED,   /* the write of a new change failed: tell the user */
    ROUNDIE_SETTING_PENDING,  /* still not stored */
} roundie_setting_result_t;

/* Any task, after the value changed. The caller wakes the writer. */
static inline void roundie_setting_changed(roundie_setting_t *setting)
{
    atomic_store(&setting->fresh, true);
    atomic_store(&setting->dirty, true);
}

/* Writer task: writes a pending change. A new change is written at once; a
 * retry waits ROUNDIE_SETTING_RETRY_US, except for now_us INT64_MAX (before a
 * restart). */
static inline roundie_setting_result_t roundie_setting_persist(roundie_setting_t *setting, int64_t now_us)
{
    if (setting->failed && !atomic_load(&setting->fresh) && now_us < setting->retry_at_us && now_us != INT64_MAX) {
        return ROUNDIE_SETTING_PENDING;
    }
    if (!atomic_exchange(&setting->dirty, false)) {
        return ROUNDIE_SETTING_STORED;
    }
    bool fresh = atomic_exchange(&setting->fresh, false);
    if (setting->write()) {
        setting->failed = false;
        return ROUNDIE_SETTING_STORED;
    }
    /* A change made during the failed write is covered by the same retry. */
    atomic_store(&setting->dirty, true);
    bool report = fresh || !setting->failed;
    setting->failed = true;
    setting->retry_at_us = now_us == INT64_MAX ? 0 : now_us + ROUNDIE_SETTING_RETRY_US;
    return report ? ROUNDIE_SETTING_FAILED : ROUNDIE_SETTING_PENDING;
}
