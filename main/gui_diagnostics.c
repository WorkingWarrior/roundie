#include "gui_diagnostics.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"
#ifdef ESP_PLATFORM
#include "esp_private/esp_clk.h"
#include "sdkconfig.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "roundie_app_ui.h"
#include "roundie_elf.h"
#include "roundie_launcher.h"
#include "cold_bss.h"

#define TRACE_COUNT 32U
#define TRACE_FIELDS 33U
#define BENCH_FRAME_PIXELS 129600U
#define BENCH_FRAMES_MIN 30U
#define BENCH_FRAMES_MAX 1000U
/* The running image's configuration, reported with every benchmark. */
#ifdef ESP_PLATFORM
#define EXP_CPU_MHZ (esp_clk_cpu_freq() / 1000000)
#define EXP_HZ CONFIG_FREERTOS_HZ
#define EXP_REFR_MS CONFIG_LV_DEF_REFR_PERIOD
#define EXP_STRIP CONFIG_ROUNDIE_LCD_STRIP_LINES
#else
#define EXP_CPU_MHZ 0
#define EXP_HZ 0
#define EXP_REFR_MS 0
#define EXP_STRIP 0
#endif
#if CONFIG_ROUNDIE_EXP_VIEW_HOLD
#define EXP_VIEW 1
#elif CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
#define EXP_VIEW 2
#else
#define EXP_VIEW 0
#endif
#if CONFIG_ROUNDIE_EXP_COHERENCE
#define EXP_COHERENCE 1
#else
#define EXP_COHERENCE 0
#endif
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned batch = ROUNDIE_UI_QUEUE_CAPACITY;
static uint32_t sequence;
static uint64_t traces[TRACE_COUNT][TRACE_FIELDS];
static uint64_t loops;
static uint64_t flushes;
static uint64_t pixels;
static uint32_t handler_max;
static uint32_t pump_max;
static uint32_t wake_max;
static uint32_t dma_max;
static uint32_t submit_max;
static uint32_t wait_max;
static uint32_t errors_seen;
static uint32_t dma_completions;
static uint32_t stack_min = UINT32_MAX;
static void (*_Atomic gui_wake)(void);
/* Frame periods and handler times of the running benchmark, for percentiles. */
static ROUNDIE_COLD_BSS uint32_t bench_periods[BENCH_FRAMES_MAX];
static ROUNDIE_COLD_BSS uint32_t bench_handlers[BENCH_FRAMES_MAX];
/* Coherence experiment: one LVGL refresh is what was flushed since the last
 * GUI iteration end that flushed anything. */
static roundie_gui_exp_t exp_total;
static struct {
    bool active;
    bool passive; /* records only: no invalidation by the benchmark */
    int64_t started_us;
    int64_t ended_us;
    uint64_t pixels;
    uint32_t dma_at_start;
    uint32_t dma_done;
    roundie_gui_exp_t exp_at_start;
    uint32_t requested;
    uint32_t frames;
    int64_t last_at_us;
    uint64_t period_sum_us;
    uint32_t period_min_us;
    uint32_t period_max_us;
    uint64_t handler_sum_us;
    uint32_t handler_max_us;
    uint64_t flushes;
    uint32_t errors_at_start;
    uint32_t stack_min;
} bench;

static void maximum(uint32_t *value, uint32_t sample)
{
    if (sample > *value) {
        *value = sample;
    }
}

unsigned roundie_gui_batch(void)
{
    portENTER_CRITICAL(&lock);
    unsigned value = batch;
    portEXIT_CRITICAL(&lock);
    return value;
}

void roundie_gui_set_wake(void (*wake)(void))
{
    atomic_store(&gui_wake, wake);
}

bool roundie_gui_bench_active(void)
{
    portENTER_CRITICAL(&lock);
    bool active = bench.active;
    portEXIT_CRITICAL(&lock);
    return active;
}

bool roundie_gui_bench_due(void)
{
    portENTER_CRITICAL(&lock);
    bool active = bench.active && !bench.passive;
    portEXIT_CRITICAL(&lock);
    return active;
}

void roundie_gui_exp_update(const roundie_gui_exp_t *value)
{
    portENTER_CRITICAL(&lock);
    exp_total = *value;
    portEXIT_CRITICAL(&lock);
}

/* Called with the lock held, at the end of a GUI iteration. */
static void bench_record(const roundie_gui_work_t *work, uint32_t handler_us, uint32_t stack, int64_t now_us)
{
    if (!bench.active) {
        return;
    }
    bench.flushes += work->flushes;
    bench.pixels += work->pixels;
    bench.ended_us = now_us;
    bench.dma_done = dma_completions - bench.dma_at_start;
    if (stack < bench.stack_min) {
        bench.stack_min = stack;
    }
    if (work->pixels < BENCH_FRAME_PIXELS) {
        return;
    }
    if (bench.last_at_us != 0) {
        uint32_t period_us = (uint32_t)(now_us - bench.last_at_us);
        bench.period_sum_us += period_us;
        maximum(&bench.period_max_us, period_us);
        if (period_us < bench.period_min_us) {
            bench.period_min_us = period_us;
        }
        bench.handler_sum_us += handler_us;
        bench_periods[bench.frames] = period_us;
        bench_handlers[bench.frames] = handler_us;
        maximum(&bench.handler_max_us, handler_us);
        bench.frames++;
    }
    bench.last_at_us = now_us;
    if (bench.frames >= bench.requested) {
        bench.active = false;
    }
}

void roundie_gui_record(int64_t at_us, uint32_t pump_us, uint32_t handler_us,
    uint32_t wake_us, uint32_t before, uint32_t after, uint32_t applied,
    const roundie_gui_work_t *work, uint32_t errors, uint32_t isr_done)
{
    /* GUI-only scratch, outside app_main's stack. */
    static ROUNDIE_COLD_BSS roundie_launcher_status_t nav;
    roundie_launcher_status(&nav);
    uint32_t stack = uxTaskGetStackHighWaterMark(NULL);
    int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    bench_record(work, handler_us, stack, now_us);
    loops++;
    flushes += work->flushes;
    pixels += work->pixels;
    maximum(&handler_max, handler_us);
    maximum(&pump_max, pump_us);
    maximum(&wake_max, wake_us);
    maximum(&dma_max, work->dma_max_us);
    maximum(&submit_max, work->submit_max_us);
    maximum(&wait_max, work->wait_max_us);
    errors_seen = errors;
    dma_completions = isr_done;
    if (stack < stack_min) {
        stack_min = stack;
    }
    /* Idle polling cannot evict useful transitions. Stop at serial exhaustion. */
    if ((work->flushes != 0 || applied != 0 || before != 0 || handler_us > 20000) && sequence != UINT32_MAX) {
        sequence++;
        const uint64_t sample[TRACE_FIELDS] = {sequence, (uint64_t)at_us,
            nav.state, nav.request, nav.generation, batch, before, after, applied,
            pump_us, handler_us, wake_us, work->flushes, work->done, work->pixels,
            work->submit_us, work->dma_us, work->wait_us, work->render_us,
            work->invalidations, work->invalid_pixels, work->full_invalidations,
            work->swap_us, work->driver_us, work->layout_us, work->carry_done,
            work->last_submit_id, work->last_done_id, work->submit_driver_max_us,
            work->submit_swap_max_us, work->scale_us, work->scaled_pixels, work->chunks};
        memcpy(traces[(sequence - 1) % TRACE_COUNT], sample, sizeof(sample));
    }
    portEXIT_CRITICAL(&lock);
}

static bool cursor_number(const char *text, uint32_t *value)
{
    if (*text == '\0') {
        return false;
    }
    uint32_t result = 0;
    while (*text != '\0') {
        unsigned digit = (unsigned)(*text++ - '0');
        if (digit > 9 || result > (UINT32_MAX - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}

/* BENCH <frames> starts consecutive full-frame invalidation in the GUI task;
 * BENCH reports it. Frame period spans GUI iteration ends, not panel scanout. */
static int ascending(const void *left, const void *right)
{
    uint32_t a = *(const uint32_t *)left;
    uint32_t b = *(const uint32_t *)right;
    return a < b ? -1 : a > b;
}

/* Nearest rank of a sorted set. */
static uint32_t rank(const uint32_t *sorted, uint32_t count, uint32_t percent)
{
    return count == 0 ? 0 : sorted[(count * percent + 99U) / 100U - 1U];
}

static void bench_command(const char *operation, const char *id, int parsed)
{
    esp_err_t result = parsed;
    uint32_t requested = 0;
    bool start = operation[5] == ' ';
    bool passive = false;
    if (result == ESP_OK && start) {
        /* "BENCH 300 P": record only, for an application that draws itself. */
        char number[12];
        size_t length = strlen(operation + 6);
        passive = length > 2 && strcmp(operation + 6 + length - 2, " P") == 0;
        length -= passive ? 2 : 0;
        if (length >= sizeof(number)) {
            result = ESP_ERR_INVALID_ARG;
        } else {
            memcpy(number, operation + 6, length);
            number[length] = '\0';
            result = cursor_number(number, &requested) ? ESP_OK : ESP_ERR_INVALID_ARG;
        }
    }
    if (result == ESP_OK && start && (requested < BENCH_FRAMES_MIN || requested > BENCH_FRAMES_MAX)) {
        result = ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&lock);
    if (result == ESP_OK && start && bench.active) {
        result = ESP_ERR_INVALID_STATE;
    } else if (result == ESP_OK && start) {
        memset(&bench, 0, sizeof(bench));
        bench.active = true;
        bench.requested = requested;
        bench.period_min_us = UINT32_MAX;
        bench.errors_at_start = errors_seen;
        bench.stack_min = UINT32_MAX;
        bench.passive = passive;
        bench.started_us = esp_timer_get_time();
        bench.dma_at_start = dma_completions;
        bench.exp_at_start = exp_total;
    }
    bool started = result == ESP_OK && start;
    bool active = bench.active;
    uint32_t wanted = bench.requested;
    uint32_t frames = bench.frames;
    uint64_t period_sum_us = bench.period_sum_us;
    uint32_t period_min_us = bench.period_min_us;
    uint32_t period_max_us = bench.period_max_us;
    uint64_t handler_sum_us = bench.handler_sum_us;
    uint32_t handler_max_us = bench.handler_max_us;
    uint64_t bench_flushes = bench.flushes;
    uint32_t errors = errors_seen - bench.errors_at_start;
    uint32_t bench_stack_min = bench.stack_min;
    bool was_passive = bench.passive;
    uint64_t bench_pixels = bench.pixels;
    uint32_t dma_done = bench.dma_done;
    uint64_t span_us = bench.ended_us > bench.started_us ? (uint64_t)(bench.ended_us - bench.started_us) : 0;
    roundie_gui_exp_t exp = {
        .presents = exp_total.presents - bench.exp_at_start.presents,
        .render_overlaps = exp_total.render_overlaps - bench.exp_at_start.render_overlaps,
        .refreshes = exp_total.refreshes - bench.exp_at_start.refreshes,
        .mixed = exp_total.mixed - bench.exp_at_start.mixed,
        .foreign = exp_total.foreign - bench.exp_at_start.foreign,
        .stale = exp_total.stale - bench.exp_at_start.stale,
    };
    portEXIT_CRITICAL(&lock);
    /* The arrays are complete and no longer written once inactive. */
    static uint32_t percentiles[6];
    if (!active) {
        qsort(bench_periods, frames, sizeof(bench_periods[0]), ascending);
        qsort(bench_handlers, frames, sizeof(bench_handlers[0]), ascending);
    }
    for (unsigned i = 0; i < 3; i++) {
        static const uint32_t percent[3] = {50, 95, 99};
        percentiles[i] = active ? 0 : rank(bench_periods, frames, percent[i]);
        percentiles[3 + i] = active ? 0 : rank(bench_handlers, frames, percent[i]);
    }
    void (*wake)(void) = atomic_load(&gui_wake);
    if (started && wake != NULL) {
        wake();
    }
    static char response[1200];
    int length = snprintf(response, sizeof(response), "\n!RP1 %s %d {\"format\":3,\"active\":%u,"
        "\"requested\":%" PRIu32 ",\"frames\":%" PRIu32 ",\"period_sum_us\":%" PRIu64
        ",\"period_min_us\":%" PRIu32 ",\"period_max_us\":%" PRIu32 ",\"handler_sum_us\":%" PRIu64
        ",\"handler_max_us\":%" PRIu32 ",\"flushes\":%" PRIu64 ",\"errors\":%" PRIu32
        ",\"stack_min\":%" PRIu32 ",\"passive\":%u,\"span_us\":%" PRIu64 ",\"pixels\":%" PRIu64
        ",\"dma_done\":%" PRIu32 ",\"period_p\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 "]"
        ",\"handler_p\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 "],\"presents\":%" PRIu32
        ",\"render_overlaps\":%" PRIu32 ",\"checked\":%" PRIu32 ",\"mixed\":%" PRIu32 ",\"foreign\":%" PRIu32 ",\"stale\":%" PRIu32
        ",\"cfg\":{\"cpu_mhz\":%d,\"hz\":%d,\"refr_ms\":%d,\"strip\":%d,\"view\":%d,\"coherence\":%d}}\n",
        id, (int)result, active ? 1U : 0U, wanted, frames, period_sum_us, period_min_us, period_max_us,
        handler_sum_us, handler_max_us, bench_flushes, errors, bench_stack_min, was_passive ? 1U : 0U, span_us,
        bench_pixels, dma_done, percentiles[0], percentiles[1], percentiles[2], percentiles[3], percentiles[4],
        percentiles[5], exp.presents, exp.render_overlaps, exp.refreshes, exp.mixed, exp.foreign, exp.stale,
        (int)EXP_CPU_MHZ, EXP_HZ, EXP_REFR_MS, EXP_STRIP,
        EXP_VIEW, EXP_COHERENCE);
    if (length > 0 && (size_t)length < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
    }
}

bool roundie_gui_command(const char *operation, const char *id, int parsed)
{
    if (strcmp(operation, "BENCH") == 0 || strncmp(operation, "BENCH ", 6) == 0) {
        bench_command(operation, id, parsed);
        return true;
    }
    bool perf = strcmp(operation, "PERF") == 0;
    bool cursor = strncmp(operation, "PERF ", 5) == 0;
    bool tuning = strncmp(operation, "BATCH ", 6) == 0;
    if (!perf && !cursor && !tuning) {
        return false;
    }
    esp_err_t result = parsed;
    uint32_t requested = 0;
    if (result == ESP_OK && (cursor || tuning) &&
        !cursor_number(operation + (cursor ? 5 : 6), &requested)) {
        result = ESP_ERR_INVALID_ARG;
    }
    if (result == ESP_OK && tuning) {
        if (requested != ROUNDIE_UI_BATCH && requested != ROUNDIE_UI_QUEUE_CAPACITY) {
            result = ESP_ERR_INVALID_ARG;
        } else if (roundie_elf_busy()) {
            result = ESP_ERR_INVALID_STATE;
        } else {
            portENTER_CRITICAL(&lock);
            batch = requested;
            portEXIT_CRITICAL(&lock);
        }
    }
    /* One worker owns reply scratch. Serialize outside the lock. */
    static uint64_t trace[TRACE_FIELDS];
    static ROUNDIE_COLD_BSS char response[1400];
    uint32_t oldest;
    uint32_t latest;
    uint64_t summary[14];
    portENTER_CRITICAL(&lock);
    oldest = sequence > TRACE_COUNT ? sequence - TRACE_COUNT + 1 : (sequence != 0 ? 1 : 0);
    latest = sequence;
    uint32_t wanted = requested < oldest ? oldest : requested != UINT32_MAX ? requested + 1 : 0;
    memset(trace, 0, sizeof(trace));
    if (cursor && wanted != 0 && wanted <= latest) {
        memcpy(trace, traces[(wanted - 1) % TRACE_COUNT], sizeof(trace));
    }
    const uint64_t values[14] = {batch, loops, flushes, pixels, errors_seen,
        handler_max, pump_max, wake_max, dma_max, submit_max, wait_max, stack_min, sequence, dma_completions};
    memcpy(summary, values, sizeof(values));
    portEXIT_CRITICAL(&lock);
    int length = snprintf(response, sizeof(response), "\n!RP1 %s %d {\"format\":4,\"oldest\":%" PRIu32
        ",\"latest\":%" PRIu32 ",\"summary\":[", id, (int)result, oldest, latest);
    for (unsigned i = 0; i < 14 + TRACE_FIELDS; i++) {
        if (length < 0 || (size_t)length >= sizeof(response)) {
            return true;
        }
        uint64_t value = i < 14 ? summary[i] : trace[i - 14];
        int added = snprintf(response + length, sizeof(response) - (size_t)length,
            "%s%" PRIu64, i == 14 ? "],\"trace\":[" : (i == 0 ? "" : ","), value);
        if (added < 0) {
            return true;
        }
        length += added;
    }
    if (length > 0 && (size_t)length + 4 < sizeof(response)) {
        memcpy(response + length, "]}\n", 4);
        usb_serial_jtag_write_bytes(response, (size_t)length + 3, pdMS_TO_TICKS(100));
    }
    return true;
}
