#include "heap_audit.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_HEAP_AUDIT
#include <inttypes.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#if CONFIG_HEAP_TASK_TRACKING
#include "esp_heap_task_info.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "lvgl.h"

#define AUDIT_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define AUDIT_PERIOD_MS 5U
#define AUDIT_STEP_BYTES 256U
#define AUDIT_DUMP_US (90LL * 1000000LL)

static const char *TAG = "heap_audit";

/* Samples the internal heap: the heap's own minimum-ever is exact, the
 * sample only dates it to within one period (and to the task that ran). */
static void audit_task(void *argument)
{
    (void)argument;
    size_t logged_minimum = SIZE_MAX;
    bool dumped = false;
    for (;;) {
        size_t minimum = heap_caps_get_minimum_free_size(AUDIT_CAPS);
        if (logged_minimum == SIZE_MAX || minimum + AUDIT_STEP_BYTES <= logged_minimum) {
            logged_minimum = minimum;
            ESP_LOGI(TAG, "HEAPLOW t=%" PRId64 " min=%zu free=%zu largest=%zu", esp_timer_get_time(), minimum,
                     heap_caps_get_free_size(AUDIT_CAPS), heap_caps_get_largest_free_block(AUDIT_CAPS));
        }
        if (!dumped && esp_timer_get_time() >= AUDIT_DUMP_US) {
            dumped = true;
            ESP_LOGI(TAG, "HEAPDUMP begin t=%" PRId64 " free=%zu min=%zu largest=%zu", esp_timer_get_time(),
                     heap_caps_get_free_size(AUDIT_CAPS), heap_caps_get_minimum_free_size(AUDIT_CAPS),
                     heap_caps_get_largest_free_block(AUDIT_CAPS));
#if CONFIG_HEAP_TASK_TRACKING
            heap_caps_print_all_task_stat_overview(stdout);
            heap_caps_print_all_task_stat(stdout);
#endif
            heap_caps_print_heap_info(AUDIT_CAPS);
            fflush(stdout); /* vfs-ok: console stdout, not /storage */
            ESP_LOGI(TAG, "HEAPDUMP end");
        }
        vTaskDelay(pdMS_TO_TICKS(AUDIT_PERIOD_MS) > 0 ? pdMS_TO_TICKS(AUDIT_PERIOD_MS) : 1);
    }
}

/* GUI task only (lv_mem_monitor walks the LVGL pool): once a second, the
 * built-in pool's peak use, logged when it grows by a step. */
void roundie_heap_audit_gui_poll(void)
{
    static int64_t next_us;
    static size_t logged_peak;
    int64_t now = esp_timer_get_time();
    if (now < next_us) {
        return;
    }
    next_us = now + 1000000;
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    if (logged_peak == 0 || monitor.max_used >= logged_peak + AUDIT_STEP_BYTES) {
        logged_peak = monitor.max_used;
        ESP_LOGI(TAG, "LVMEM t=%" PRId64 " peak=%zu used=%zu free=%zu biggest=%zu frag=%u total=%zu", now,
                 monitor.max_used, monitor.total_size - monitor.free_size, monitor.free_size,
                 monitor.free_biggest_size, (unsigned)monitor.frag_pct, monitor.total_size);
    }
}

void roundie_heap_audit_start(void)
{
    /* Stack and TCB in PSRAM: the audit takes no internal heap itself. */
    if (xTaskCreatePinnedToCoreWithCaps(audit_task, "heap_audit", 4096, NULL, 2, NULL, 0, MALLOC_CAP_SPIRAM) !=
        pdPASS) {
        ESP_LOGE(TAG, "heap audit task not created");
    }
}
#else
void roundie_heap_audit_start(void)
{
}

void roundie_heap_audit_gui_poll(void)
{
}
#endif
