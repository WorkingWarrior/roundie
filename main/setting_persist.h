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
    bool failed;         /* the last write failed; writer task only */
    int64_t retry_at_us; /* writer task only */
} roundie_setting_t;

typedef enum {
    ROUNDIE_SETTING_STORED,   /* nothing is pending */
    ROUNDIE_SETTING_FAILED,   /* this write failed, the previous one did not */
    ROUNDIE_SETTING_PENDING,  /* still not stored */
} roundie_setting_result_t;

/* Any task, after the value changed. The caller wakes the writer. */
static inline void roundie_setting_changed(roundie_setting_t *setting)
{
    atomic_store(&setting->dirty, true);
}

/* Writer task: writes a pending change. After a failure the next try waits
 * ROUNDIE_SETTING_RETRY_US; now_us INT64_MAX tries at once (before a
 * restart). */
static inline roundie_setting_result_t roundie_setting_persist(roundie_setting_t *setting, int64_t now_us)
{
    if (setting->failed && now_us < setting->retry_at_us && now_us != INT64_MAX) {
        return ROUNDIE_SETTING_PENDING;
    }
    if (!atomic_exchange(&setting->dirty, false)) {
        return ROUNDIE_SETTING_STORED;
    }
    if (setting->write()) {
        setting->failed = false;
        return ROUNDIE_SETTING_STORED;
    }
    /* A change made during the failed write is covered by the same retry. */
    atomic_store(&setting->dirty, true);
    bool first = !setting->failed;
    setting->failed = true;
    setting->retry_at_us = now_us == INT64_MAX ? 0 : now_us + ROUNDIE_SETTING_RETRY_US;
    return first ? ROUNDIE_SETTING_FAILED : ROUNDIE_SETTING_PENDING;
}
