#pragma once

#include <stdint.h>

/* E5b.2 (docs/performance-tracing.md section 11): the longest gap between two
 * task watchdog feeds of the GUI and system_worker while subscribed, for the
 * watchdog margin (CONFIG_ESP_TASK_WDT_TIMEOUT_S). Recorded in development
 * images only (CONFIG_ROUNDIE_DEV_ELF, RS1 IOSTAT); no-ops otherwise.
 * io_worker keeps its own record (io_worker.c). */
typedef enum {
    ROUNDIE_WATCHDOG_GAP_GUI = 0,
    ROUNDIE_WATCHDOG_GAP_SYSTEM,
    ROUNDIE_WATCHDOG_GAP_COUNT,
} roundie_watchdog_gap_site_t;

/* After a subscription (esp_task_wdt_add resets the timer): no gap counts
 * across the time the task was not subscribed. */
void roundie_watchdog_gap_subscribed(roundie_watchdog_gap_site_t site);
/* After esp_task_wdt_reset(). */
void roundie_watchdog_gap_fed(roundie_watchdog_gap_site_t site);
int64_t roundie_watchdog_gap_max_us(roundie_watchdog_gap_site_t site);
void roundie_watchdog_gap_clear(void);
