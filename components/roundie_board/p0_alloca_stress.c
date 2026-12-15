/* P0 diagnostic experiment (docs/progress.md, E5b.2), never in production.
 *
 * Question: does CPU1 stop making progress at a MOVSP when the executor's
 * assist-debug stack-pointer monitor is armed? Every iteration spills the
 * register windows and then allocates a VLA, so each MOVSP takes the alloca
 * exception, the path where P0 was found (i2c_master.c:436, 0.3.185 and
 * 0.3.186). Expected if the hypothesis holds: no hang before the monitor is
 * armed (first application launch), a task watchdog soon after it. */
#include "p0_alloca_stress.h"

#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xtensa/hal.h"

#define STRESS_CORE 1
#define STRESS_PRIORITY 1
#define STRESS_STACK_BYTES 3072
#define STRESS_CALLS_PER_TICK 200

static const char *TAG = "p0_stress";
static volatile uint32_t s_sink;
static volatile uint32_t s_length = 1;
static volatile uint32_t s_iterations;

/* The VLA is declared after the spill, so its MOVSP runs with the caller's
 * frame spilled and raises the alloca exception. */
static void __attribute__((noinline)) spill_then_vla(void)
{
    xthal_window_spill();
    {
        volatile uint8_t buffer[s_length];
        buffer[0] = (uint8_t)s_iterations;
        s_sink = s_sink + buffer[0];
    }
}

static void stress_task(void *argument)
{
    (void)argument;
    ESP_LOGI(TAG, "started on CPU%d", xPortGetCoreID());
    for (;;) {
        for (int call = 0; call < STRESS_CALLS_PER_TICK; call++) {
            spill_then_vla();
        }
        s_iterations = s_iterations + 1U;
        vTaskDelay(1);
    }
}

void roundie_p0_alloca_stress_start(void)
{
    BaseType_t created = xTaskCreatePinnedToCore(stress_task, "p0_stress", STRESS_STACK_BYTES, NULL,
                                                 STRESS_PRIORITY, NULL, STRESS_CORE);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "task not created");
    }
}

uint32_t roundie_p0_alloca_stress_iterations(void)
{
    return s_iterations;
}
