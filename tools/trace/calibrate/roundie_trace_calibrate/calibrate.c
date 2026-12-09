/* Diagnostic builds only (docs/performance-tracing.md).
 *
 * Every 5 s a priority-1 task on core 0 times, with the cycle counter and
 * interrupts enabled, 100 runs each of: an empty trace mark pair (trace
 * builds only), a semaphore give nobody waits for, a roundie_lock/unlock
 * pair, esp_timer_get_time() and an esp_timer one-shot start/stop pair, and
 * the wake of a higher-priority task on the same core, from the give to the
 * woken task running: blocked with a tick timeout ("wake tick"), or blocked
 * without one behind an armed one-shot esp_timer that it stops on waking
 * ("wake timer", the executor's wait while an application is loaded). It
 * logs the minimum and mean cycles of each and, in a trace build, whether
 * the host was recording. The minimum
 * is the cost; the mean includes interrupts. The same task in a build
 * without SystemView (-DROUNDIE_CALIBRATE=ON) gives the production cost of
 * the kernel primitives, the reference for the instrumentation's overhead. */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_private/startup_internal.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "roundie_platform.h"
#include "roundie_trace.h"

#define CALIBRATION_RUNS 100U
#define CALIBRATION_PERIOD_MS 5000U

typedef struct {
    uint32_t min;
    uint32_t sum;
} cycles_t;

static void cycles_add(cycles_t *cycles, uint32_t value)
{
    cycles->sum += value;
    if (value < cycles->min) {
        cycles->min = value;
    }
}

static SemaphoreHandle_t ping;
static esp_timer_handle_t sleeper_timer;
static TaskHandle_t calibrator;
static volatile bool sleeper_timed;
static volatile uint32_t sleeper_woke;

static void sleeper_expired(void *unused)
{
    (void)unused;
    (void)xSemaphoreGive(ping);
}

static void sleeper(void *unused)
{
    (void)unused;
    for (;;) {
        if (sleeper_timed && esp_timer_start_once(sleeper_timer, 1000000U) == ESP_OK) {
            (void)xSemaphoreTake(ping, portMAX_DELAY);
            (void)esp_timer_stop(sleeper_timer);
        } else {
            (void)xSemaphoreTake(ping, pdMS_TO_TICKS(1000));
        }
        sleeper_woke = esp_cpu_get_cycle_count();
        xTaskNotifyGive(calibrator);
    }
}

/* One give to the blocked sleeper; it runs at once (priority 2, same core). */
static void wake_add(cycles_t *cycles, bool timed)
{
    sleeper_timed = timed;
    (void)xSemaphoreGive(ping); /* a pass in the old mode */
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (uint32_t i = 0; i < CALIBRATION_RUNS; i++) {
        uint32_t started = esp_cpu_get_cycle_count();
        (void)xSemaphoreGive(ping);
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        cycles_add(cycles, sleeper_woke - started);
    }
}

static void calibrate(void *unused)
{
    (void)unused;
    SemaphoreHandle_t idle = xSemaphoreCreateBinary();
    roundie_lock_t lock = ROUNDIE_LOCK_INITIALIZER;
    const esp_timer_create_args_t args = {
        .callback = sleeper_expired,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "cal_sleep",
    };
    calibrator = xTaskGetCurrentTaskHandle();
    ping = xSemaphoreCreateBinary();
    if (idle == NULL || ping == NULL || esp_timer_create(&args, &sleeper_timer) != ESP_OK ||
        xTaskCreatePinnedToCore(sleeper, "trace_sleep", 2048, NULL, 2, NULL, 0) != pdPASS) {
        ESP_LOGE("calibrate", "setup failed");
        vTaskDelete(NULL);
    }
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(CALIBRATION_PERIOD_MS));
        cycles_t mark = {UINT32_MAX, 0};
        cycles_t give = {UINT32_MAX, 0};
        cycles_t locked = {UINT32_MAX, 0};
        cycles_t clock = {UINT32_MAX, 0};
        cycles_t timer = {UINT32_MAX, 0};
        cycles_t wake_tick = {UINT32_MAX, 0};
        cycles_t wake_timer = {UINT32_MAX, 0};
        for (uint32_t i = 0; i < CALIBRATION_RUNS; i++) {
            uint32_t started = esp_cpu_get_cycle_count();
            ROUNDIE_TRACE_BEGIN(ROUNDIE_TRACE_CALIBRATE);
            ROUNDIE_TRACE_END(ROUNDIE_TRACE_CALIBRATE);
            cycles_add(&mark, esp_cpu_get_cycle_count() - started);

            started = esp_cpu_get_cycle_count();
            (void)xSemaphoreGive(idle);
            cycles_add(&give, esp_cpu_get_cycle_count() - started);
            (void)xSemaphoreTake(idle, 0);

            started = esp_cpu_get_cycle_count();
            roundie_lock(&lock);
            roundie_unlock(&lock);
            cycles_add(&locked, esp_cpu_get_cycle_count() - started);

            started = esp_cpu_get_cycle_count();
            (void)esp_timer_get_time();
            cycles_add(&clock, esp_cpu_get_cycle_count() - started);

            started = esp_cpu_get_cycle_count();
            (void)esp_timer_start_once(sleeper_timer, 1000000U);
            (void)esp_timer_stop(sleeper_timer);
            cycles_add(&timer, esp_cpu_get_cycle_count() - started);
        }
        wake_add(&wake_tick, false);
        wake_add(&wake_timer, true);
#ifdef ROUNDIE_TRACE
        int recording = roundie_trace_recording();
#else
        int recording = -1; /* no SystemView in this build */
#endif
        ESP_LOGI("calibrate", "cycles min/mean, recording %d: mark %" PRIu32 "/%" PRIu32 " give %" PRIu32 "/%" PRIu32
                 " lock %" PRIu32 "/%" PRIu32 " clock %" PRIu32 "/%" PRIu32 " timer %" PRIu32 "/%" PRIu32
                 " wake tick %" PRIu32 "/%" PRIu32 " wake timer %" PRIu32 "/%" PRIu32, recording,
                 mark.min, mark.sum / CALIBRATION_RUNS, give.min, give.sum / CALIBRATION_RUNS,
                 locked.min, locked.sum / CALIBRATION_RUNS, clock.min, clock.sum / CALIBRATION_RUNS,
                 timer.min, timer.sum / CALIBRATION_RUNS, wake_tick.min, wake_tick.sum / CALIBRATION_RUNS,
                 wake_timer.min, wake_timer.sum / CALIBRATION_RUNS);
    }
}

ESP_SYSTEM_INIT_FN(roundie_trace_calibration, SECONDARY, BIT(0), 999)
{
    if (xTaskCreatePinnedToCore(calibrate, "trace_cal", 3072, NULL, 1, NULL, 0) != pdPASS) {
        return ESP_FAIL;
    }
    return ESP_OK;
}
