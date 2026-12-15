#include "input_latency.h"

#include "sdkconfig.h"

#if CONFIG_ROUNDIE_DEV_ELF
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"

/* A sample opens at an interrupt with none open and closes at its first LCD
 * transfer, or OPEN_MAX_US later without one (a press that changed nothing
 * on screen). Interrupts while one is open belong to it. */
#define OPEN_MAX_US 1000000
/* Buckets: below 4 us one per microsecond, then four per octave, linear
 * within it, up to 2^24 us: a percentile is the bucket's upper bound, at
 * most 25 % above the value (and never above the maximum). */
#define BUCKETS 96

enum { STAGE_PASS = 0, STAGE_READ, STAGE_FLUSH, STAGES };
static const char *const STAGE_NAMES[STAGES] = {"pass", "read", "flush"};

typedef struct {
    uint32_t count;
    uint32_t min_us;
    uint32_t max_us;
    uint64_t sum_us;
    uint16_t buckets[BUCKETS];
} stage_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t open_us;
static bool seen[STAGES];
static uint32_t interrupts;
static uint32_t samples;
static stage_t stages[STAGES];

static uint32_t bucket_of(uint32_t us)
{
    if (us < 4U) {
        return us;
    }
    uint32_t msb = 31U - (uint32_t)__builtin_clz(us);
    uint32_t index = 4U * (msb - 1U) + ((us >> (msb - 2U)) & 3U);
    return index < BUCKETS ? index : BUCKETS - 1U;
}

/* Exclusive upper bound of a bucket. */
static uint32_t bucket_upper(uint32_t index)
{
    if (index < 4U) {
        return index + 1U;
    }
    uint32_t msb = index / 4U + 1U;
    uint32_t quarter = index % 4U;
    return (4U + quarter + 1U) << (msb - 2U);
}

static void add(stage_t *stage, uint32_t us)
{
    if (stage->count == 0 || us < stage->min_us) {
        stage->min_us = us;
    }
    if (us > stage->max_us) {
        stage->max_us = us;
    }
    stage->count++;
    stage->sum_us += us;
    uint32_t index = bucket_of(us);
    if (stage->buckets[index] < UINT16_MAX) {
        stage->buckets[index]++;
    }
}

void roundie_input_latency_isr(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&lock);
    interrupts++;
    if (open_us == 0) {
        open_us = now;
        memset(seen, 0, sizeof(seen));
    }
    portEXIT_CRITICAL_ISR(&lock);
}

static void stage(uint32_t which)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    if (open_us != 0) {
        int64_t age = now - open_us;
        if (age > OPEN_MAX_US) {
            open_us = 0;
        } else if (!seen[which]) {
            seen[which] = true;
            add(&stages[which], (uint32_t)age);
            if (which == STAGE_FLUSH) {
                open_us = 0;
            }
        }
        if (open_us == 0) {
            samples++;
        }
    }
    portEXIT_CRITICAL(&lock);
}

void roundie_input_latency_pass(void)
{
    stage(STAGE_PASS);
}

void roundie_input_latency_read(void)
{
    stage(STAGE_READ);
}

void roundie_input_latency_flush(void)
{
    stage(STAGE_FLUSH);
}

static uint32_t percentile(const stage_t *stage, uint32_t per_mille)
{
    uint32_t total = 0;
    for (uint32_t i = 0; i < BUCKETS; i++) {
        total += stage->buckets[i];
    }
    if (total == 0) {
        return 0;
    }
    uint64_t wanted = ((uint64_t)total * per_mille + 999U) / 1000U;
    uint32_t running = 0;
    for (uint32_t i = 0; i < BUCKETS; i++) {
        running += stage->buckets[i];
        if (running >= wanted) {
            uint32_t upper = bucket_upper(i);
            return upper < stage->max_us ? upper : stage->max_us;
        }
    }
    return stage->max_us;
}

bool roundie_input_latency_command(const char *operation, const char *id)
{
    bool reset = strcmp(operation, "INLAT RESET") == 0;
    if (!reset && strcmp(operation, "INLAT") != 0) {
        return false;
    }
    static stage_t copy[STAGES];
    uint32_t copy_interrupts;
    uint32_t copy_samples;
    portENTER_CRITICAL(&lock);
    memcpy(copy, stages, sizeof(copy));
    copy_interrupts = interrupts;
    copy_samples = samples;
    if (reset) {
        memset(stages, 0, sizeof(stages));
        interrupts = 0;
        samples = 0;
        open_us = 0;
    }
    portEXIT_CRITICAL(&lock);
    char reply[640];
    int length = snprintf(reply, sizeof(reply), "\n!RS1 %s 0 {\"format\":1,\"inlat\":{\"interrupts\":%" PRIu32
                          ",\"samples\":%" PRIu32, id, copy_interrupts, copy_samples);
    for (uint32_t i = 0; i < STAGES && length > 0 && (size_t)length < sizeof(reply); i++) {
        const stage_t *s = &copy[i];
        length += snprintf(reply + length, sizeof(reply) - (size_t)length,
                           ",\"%s\":{\"n\":%" PRIu32 ",\"min\":%" PRIu32 ",\"mean\":%" PRIu32 ",\"p50\":%" PRIu32
                           ",\"p95\":%" PRIu32 ",\"p99\":%" PRIu32 ",\"max\":%" PRIu32 "}",
                           STAGE_NAMES[i], s->count, s->min_us,
                           s->count > 0 ? (uint32_t)(s->sum_us / s->count) : 0U, percentile(s, 500),
                           percentile(s, 950), percentile(s, 990), s->max_us);
    }
    if (length > 0 && (size_t)length + 4U < sizeof(reply)) {
        length += snprintf(reply + length, sizeof(reply) - (size_t)length, "}}\n");
        usb_serial_jtag_write_bytes(reply, (size_t)length, pdMS_TO_TICKS(100));
    }
    return true;
}

#else

void roundie_input_latency_isr(void)
{
}

void roundie_input_latency_pass(void)
{
}

void roundie_input_latency_read(void)
{
}

void roundie_input_latency_flush(void)
{
}

bool roundie_input_latency_command(const char *operation, const char *id)
{
    (void)operation;
    (void)id;
    return false;
}

#endif
