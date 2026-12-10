#include "manager_private.h"
#include "roundie_trace.h"
#include "idf/executor_stack.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdatomic.h>

typedef struct {
    uint8_t *bytes;
    size_t size;
} request_t;

static QueueHandle_t requests;
/* Section 9.4: posts wake the executor. Created before the task; producers
 * on other tasks read it at any time. */
static _Atomic(SemaphoreHandle_t) wake;
static TaskHandle_t task;
static atomic_bool input_owned;
/* Ends the executor's timed waits while an application is loaded (see
 * wait_for); NULL when it could not be created, then ticks time them. */
static esp_timer_handle_t wait_timer;

/* Executor stack guard (M9.1): fail closed when it cannot be armed. A light
 * sleep (M8-B) raises guard_epoch; the executor rechecks and re-arms the guard
 * before it runs native code again, and a failed recheck is final until
 * restart. */
enum { GUARD_PENDING, GUARD_ARMED, GUARD_FAILED };
static atomic_int guard_state;
static atomic_uint guard_epoch;   /* recheck requests (power manager) */
static atomic_uint guard_checked; /* the epoch the executor last checked */
static atomic_uint guard_checks;
static atomic_uint guard_failures;
static atomic_uint guard_lost;    /* lost mask of the last recheck */

void roundie_elf_guard_recheck(void)
{
    atomic_fetch_add(&guard_epoch, 1U);
}

void roundie_elf_guard_status(roundie_elf_guard_status_t *out)
{
    int state = atomic_load(&guard_state);
    out->state = state == GUARD_ARMED ? ROUNDIE_ELF_GUARD_ARMED :
        state == GUARD_FAILED ? ROUNDIE_ELF_GUARD_FAILED : ROUNDIE_ELF_GUARD_PENDING;
    out->recheck_pending = atomic_load(&guard_epoch) != atomic_load(&guard_checked);
    out->checks = atomic_load(&guard_checks);
    out->failures = atomic_load(&guard_failures);
    out->lost = atomic_load(&guard_lost);
}

/* Executor only, before every entry into native code: whether the guard is
 * armed for the current epoch. */
static bool guard_current(bool guarded)
{
    unsigned epoch = atomic_load(&guard_epoch);
    if (!guarded || epoch == atomic_load(&guard_checked)) {
        return guarded;
    }
    uint32_t lost = 0;
    bool armed = roundie_elf_stack_recheck(&lost);
    atomic_store(&guard_lost, lost);
    atomic_fetch_add(&guard_checks, 1U);
    if (!armed) {
        atomic_fetch_add(&guard_failures, 1U);
        atomic_store(&guard_state, GUARD_FAILED);
    }
    atomic_store(&guard_checked, epoch);
    return armed;
}

void roundie_elf_wake(void)
{
    SemaphoreHandle_t signal = atomic_load(&wake);
    if (signal != NULL) {
        xSemaphoreGive(signal);
    }
}

/* Ticks to wait for a hint from roundie_elf_step(), rounded up. */
static TickType_t wait_ticks(uint32_t wait_us)
{
    const uint64_t tick_us = portTICK_PERIOD_MS * 1000U;
    /* 64-bit: a deadline hint may come close to UINT32_MAX (E5b). */
    return (TickType_t)(((uint64_t)wait_us + tick_us - 1U) / tick_us);
}

static void wait_expired(void *unused)
{
    (void)unused;
    roundie_elf_wake();
}

/* Waits for a wake or `wait_us`.
 *
 * The executor is pinned to core 1, but only core 0 counts ticks: a tick
 * timeout makes it ready on core 0 without an inter-processor interrupt, and
 * core 1 runs it at its own next tick, half a period later (FreeRTOS tasks.c
 * xTaskIncrementTick, port_systick.c; measured: ready to running median
 * 4991 us at 100 Hz, docs/performance-tracing.md). A deadline of an
 * application (a timer, a budget) shorter than the idle hint is therefore
 * timed by a one-shot esp_timer to the microsecond: its give reaches a
 * blocked executor, and a give to a task blocked on another core interrupts
 * that core (measured: 27 us). Every other wait keeps the tick timeout,
 * rounded up to whole ticks (a WAIT_SHORT hint still waits a tick, never
 * spins): arming and stopping the timer around each wait added 30 us to
 * every motion event (0.3.146 vs 0.3.148, docs/performance-tracing.md).
 *
 * A wake that comes first leaves the timer to be stopped; a timer that fired
 * meanwhile leaves the semaphore given, and the next wait returns at once:
 * one extra pass of the loop, which tolerates spurious wakes anyway. */
static void wait_for(uint32_t wait_us, bool loaded)
{
    SemaphoreHandle_t signal = atomic_load(&wake);
    if (wait_us == ROUNDIE_ELF_WAIT_NONE) {
        /* E5b: no deadline; the binary semaphore keeps a wake given before
         * this take, so none is lost between the check and the wait. */
        (void)xSemaphoreTake(signal, portMAX_DELAY);
        return;
    }
    bool deadline = loaded && wait_us > ROUNDIE_ELF_WAIT_SHORT_US && wait_us < ROUNDIE_ELF_WAIT_IDLE_US;
    if (deadline && wait_timer != NULL && esp_timer_start_once(wait_timer, wait_us) == ESP_OK) {
        (void)xSemaphoreTake(signal, portMAX_DELAY);
        (void)esp_timer_stop(wait_timer);
        return;
    }
    (void)xSemaphoreTake(signal, wait_ticks(wait_us));
}

bool roundie_elf_input_busy(void)
{
    return atomic_load(&input_owned);
}

/* Loop timing of one application session, logged when its image is
 * released: how long steps (callbacks included) and the yields after a
 * batch that used its budget took. A yield longer than a tick and 1 ms is
 * "late": higher-priority work held the core after the tick
 * (docs/rep4-diag.md, executor throughput). Measurement only. */
typedef struct {
    uint32_t steps;
    int64_t step_us;
    uint32_t full_steps; /* steps that used the batch budget */
    int64_t full_us;
    uint32_t yields;
    int64_t yield_us;
    int64_t yield_max_us;
    uint32_t yield_ticks; /* tick count advanced across the yields */
    uint32_t late;
} loop_stats_t;

/* Task watchdog subscription of the executor (E5b, P6). Subscribing and
 * unsubscribing around every step cost 11.2 + 7.0 us (esp_task_wdt_add
 * allocates an entry, delete frees it; 1.85B, 0.3.168, mean of 1000), a reset
 * 2.3 us. The executor therefore stays subscribed from the first step or
 * execute() on, resets the watchdog before each, and unsubscribes only before
 * a wait with no deadline or longer than WATCH_KEEP_US. Guarantee kept: every
 * native call (execute and every step) runs subscribed, from a fresh reset;
 * a waiting executor is never what trips the watchdog. */
#define WATCH_KEEP_US ((uint32_t)CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000000U / 4U)
static bool watched;

static bool watch_begin(void)
{
    if (watched) {
        (void)esp_task_wdt_reset();
        return true;
    }
    watched = esp_task_wdt_add(NULL) == ESP_OK;
    return watched;
}

static void watch_end(void)
{
    if (watched) {
        (void)esp_task_wdt_delete(NULL);
        watched = false;
    }
}

static void execute(void *unused)
{
    (void)unused;
    roundie_elf_bind_executor(xTaskGetCurrentTaskHandle());
    /* Arming covers every sleep before it. */
    atomic_store(&guard_checked, atomic_load(&guard_epoch));
    bool guarded = roundie_elf_stack_arm();
    atomic_store(&guard_state, guarded ? GUARD_ARMED : GUARD_FAILED);
    if (!guarded) {
        ESP_LOGE("elf", "Executor stack guard unavailable; native applications are disabled");
    }
    uint8_t *retained = NULL;
    uint32_t wait_us = ROUNDIE_ELF_WAIT_NONE; /* submit() wakes after queueing */
    bool stepped_last = false; /* the hint came from roundie_elf_step() */
    loop_stats_t stats = {0};
    const int64_t tick_us = (int64_t)portTICK_PERIOD_MS * 1000;
    for (;;) {
        if (wait_us == ROUNDIE_ELF_WAIT_NONE || wait_us > WATCH_KEEP_US) {
            watch_end();
        }
        if (wait_us == 0) {
            /* A batch used its budget: lower priorities run for a tick. A
             * semaphore wait could end early on a post, so this stays a
             * delay; like a tick timeout, it ends at core 1's next tick. */
            int64_t yielded = esp_timer_get_time();
            TickType_t ticked = xTaskGetTickCount();
            vTaskDelay(1);
            stats.yield_ticks += (uint32_t)(xTaskGetTickCount() - ticked);
            yielded = esp_timer_get_time() - yielded;
            stats.yields++;
            stats.yield_us += yielded;
            if (yielded > stats.yield_max_us) {
                stats.yield_max_us = yielded;
            }
            if (yielded > tick_us + 1000) {
                stats.late++;
            }
        } else {
            wait_for(wait_us, stepped_last);
        }
        /* Without a step below (nothing loaded, no control pending, or a
         * frozen instance), only a wake brings work. */
        wait_us = ROUNDIE_ELF_WAIT_NONE;
        stepped_last = false;
        request_t request;
        if (xQueueReceive(requests, &request, 0) == pdTRUE) {
            /* Idle task is unsubscribed. A non-returning native callback trips
             * the configured system watchdog; never delete/unload it forcibly. */
            guarded = guard_current(guarded);
            if (guarded && watch_begin()) {
                roundie_elf_execute(request.bytes, request.size);
            } else {
                roundie_elf_cancel_prepare();
            }
            retained = request.bytes;
        }
        roundie_elf_status_t current;
        roundie_elf_status(&current);
        /* A loaded application's callbacks are native code too; with the
         * guard lost it stays frozen rather than run unguarded. */
        if (current.state != ROUNDIE_ELF_UNLOADED) {
            guarded = guard_current(guarded);
        }
        if (current.state != ROUNDIE_ELF_UNLOADED && !guarded) {
            continue;
        }
        if ((current.state != ROUNDIE_ELF_UNLOADED ||
             current.control_submitted != current.control_completed) && watch_begin()) {
            int64_t stepped = esp_timer_get_time();
            ROUNDIE_TRACE_BEGIN(ROUNDIE_TRACE_STEP);
            wait_us = roundie_elf_step(stepped);
            ROUNDIE_TRACE_END(ROUNDIE_TRACE_STEP);
            stepped_last = true;
            stepped = esp_timer_get_time() - stepped;
            stats.steps++;
            stats.step_us += stepped;
            if (wait_us == 0) {
                stats.full_steps++;
                stats.full_us += stepped;
            }
        }
        roundie_elf_status(&current);
        if (current.state == ROUNDIE_ELF_UNLOADED && retained != NULL) {
            if (stats.yields > 0U) {
                ESP_LOGI("elf", "Executor session: steps=%" PRIu32 " step_us=%" PRId64 " full_steps=%" PRIu32
                         " full_us=%" PRId64 " yields=%" PRIu32 " yield_us=%" PRId64 " yield_max_us=%" PRId64
                         " yield_ticks=%" PRIu32 " late=%" PRIu32,
                         stats.steps, stats.step_us, stats.full_steps, stats.full_us, stats.yields, stats.yield_us,
                         stats.yield_max_us, stats.yield_ticks, stats.late);
            }
            stats = (loop_stats_t){0};
            roundie_elf_storage4_timing_t storage;
            roundie_elf_storage4_slowest(&storage);
            if (storage.total_us > 0) {
                ESP_LOGI("elf", "Slowest storage job: kind=%" PRIu32 " total_us=%" PRId64 " wait_us=%" PRId64
                         " scan_us=%" PRId64 " run_us=%" PRId64 " files=%" PRIu32,
                         storage.kind, storage.total_us, storage.wait_us, storage.scan_us, storage.run_us,
                         storage.files);
            }
            heap_caps_free(retained);
            retained = NULL;
            atomic_store(&input_owned, false);
            roundie_elf_worker_wake(); /* roundie_elf_busy() is now false (E5b) */
        }
    }
}

static esp_err_t submit(uint8_t *bytes, size_t size, uint32_t abi_version)
{
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    if (!roundie_elf_validate(bytes, size, &info, error) ||
        (info.abi_version != abi_version && !(abi_version == 2 && (info.abi_version == 3 || info.abi_version == 4)))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (atomic_load(&guard_state) == GUARD_FAILED) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&input_owned, &expected, true)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!roundie_elf_prepare()) {
        atomic_store(&input_owned, false);
        return ESP_ERR_INVALID_STATE;
    }
    if (requests == NULL) {
        requests = xQueueCreate(1, sizeof(request_t));
    }
    if (atomic_load(&wake) == NULL) {
        atomic_store(&wake, xSemaphoreCreateBinary());
    }
    if (wait_timer == NULL && task == NULL) { /* before the executor reads it */
        const esp_timer_create_args_t args = {
            .callback = wait_expired,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "elf_wait",
        };
        if (esp_timer_create(&args, &wait_timer) != ESP_OK) {
            wait_timer = NULL;
            ESP_LOGW("elf", "Executor wait timer unavailable; waits end at ticks");
        }
    }
    if (requests == NULL || atomic_load(&wake) == NULL) {
        roundie_elf_cancel_prepare();
        atomic_store(&input_owned, false);
        return ESP_ERR_NO_MEM;
    }
    if (task == NULL && !roundie_elf_stack_create(execute, &task)) {
        vQueueDelete(requests);
        requests = NULL;
        roundie_elf_cancel_prepare();
        atomic_store(&input_owned, false);
        return ESP_ERR_NO_MEM;
    }
    request_t request = {bytes, size};
    if (xQueueSend(requests, &request, 0) != pdTRUE) {
        roundie_elf_cancel_prepare();
        atomic_store(&input_owned, false);
        return ESP_ERR_INVALID_STATE;
    }
    roundie_elf_wake();
    return ESP_OK;
}

esp_err_t roundie_elf_submit(uint8_t *bytes, size_t size)
{
    return submit(bytes, size, 1);
}

esp_err_t roundie_elf_start(uint8_t *bytes, size_t size)
{
    return submit(bytes, size, 2);
}
