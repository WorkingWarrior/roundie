/* P0 diagnostic experiment (E5b.2), never in production.
 *
 * Question: does the panic hook keep a system fault that touches the
 * executor's guard page out of the application's account? A core-0 task
 * waits until the executor stack is armed (first application launch), waits
 * PROBE_DELAY_S more, then reads the guard page 0x200 bytes below its top,
 * inside the attribution window, as an overflow would. The executor's red
 * zone is untouched, so the expected record is not app_stack_overflow.
 *
 * With CONFIG_ROUNDIE_P0_CACHE_OFF_PANIC the task instead disables the caches
 * (and stalls the other core) as a Flash write does, then executes an illegal
 * instruction from IRAM: a system fault with the cache unavailable. Expected:
 * one panic, no nested exception, a core record (not the application's). */
#include "p0_guard_probe.h"

#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "roundie_elf_crash.h"
#if CONFIG_ROUNDIE_P0_CACHE_OFF_PANIC
#include "esp_attr.h"
#include "esp_private/cache_utils.h"
#endif

#define PROBE_CORE 0
#define PROBE_PRIORITY 1
#define PROBE_STACK_BYTES 3072
#define PROBE_DELAY_S 30

static const char *TAG = "p0_probe";

#if CONFIG_ROUNDIE_P0_CACHE_OFF_PANIC
static void IRAM_ATTR __attribute__((noinline)) fault_with_cache_off(void)
{
    spi_flash_disable_interrupts_caches_and_other_cpu();
    __asm__ volatile("ill");
}
#endif

static void probe_task(void *unused)
{
    (void)unused;
    roundie_elf_crash_stack_t stack = {0};
    while (stack.armed == 0U) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        roundie_elf_crash_executor_layout(&stack);
    }
#if CONFIG_ROUNDIE_P0_CACHE_OFF_PANIC
    ESP_LOGW(TAG, "executor armed; illegal instruction with the cache off in %d s", PROBE_DELAY_S);
    vTaskDelay(pdMS_TO_TICKS(PROBE_DELAY_S * 1000));
    ESP_LOGW(TAG, "core %d disables the cache", PROBE_CORE);
    vTaskDelay(pdMS_TO_TICKS(50));
    fault_with_cache_off();
#endif
    ESP_LOGW(TAG, "executor armed; reading the guard page in %d s", PROBE_DELAY_S);
    vTaskDelay(pdMS_TO_TICKS(PROBE_DELAY_S * 1000));
    volatile const uint32_t *target = (volatile const uint32_t *)(stack.stack_low - 0x200U);
    ESP_LOGW(TAG, "core %d reads %p", PROBE_CORE, (const void *)target);
    vTaskDelay(pdMS_TO_TICKS(50));
    uint32_t value = *target;
    ESP_LOGE(TAG, "read returned %08lx", (unsigned long)value);
    vTaskDelete(NULL);
}

void roundie_p0_guard_probe_start(void)
{
    if (xTaskCreatePinnedToCore(probe_task, "p0_probe", PROBE_STACK_BYTES, NULL, PROBE_PRIORITY, NULL,
                                PROBE_CORE) != pdPASS) {
        ESP_LOGE(TAG, "probe task not created");
    }
}
