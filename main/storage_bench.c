#include "storage_bench.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_DEV_PACKAGES
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "driver/usb_serial_jtag.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_private/flash_mmap.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "psa/crypto.h"
#include "app_runtime.h"
#include "stall_probe.h"
#include "roundie_bounded_io.h"
#include "roundie_storage_io.h"
#include "storage_diagnostics.h"

#define BENCH_DIRECTORY "/storage/dev"
#define BENCH_CHUNK 4096U
/* Feed the task watchdog every 64 KiB; the worker is subscribed to it. */
#define BENCH_CHUNKS_PER_FEED 16U
/* Space kept free beyond the file for LittleFS metadata and other writers. */
#define BENCH_RESERVE (128U * 1024U)
/* Fixed seed of the test pattern; tools/hardware_validation/run_e0.py
 * computes the same bytes to check the reported SHA-256. */
#define BENCH_SEED 0x9E3779B9U

typedef enum {
    BENCH_PREP,
    BENCH_READ,
    BENCH_DEL,
} bench_operation_t;

typedef struct {
    uint32_t bytes;
    int64_t write_us;
    int64_t read_us;
    int64_t sha_us;
    int64_t total_us;
    int64_t chunk_max_us;
    size_t total;
    size_t used;
    bool usage;
    char digest[65];
} bench_result_t;

/* System worker only: the sole owner of this scratch. */
static uint8_t chunk[BENCH_CHUNK];

static bool parse(const char *operation, bench_operation_t *kind, uint32_t *kib)
{
    const char *size;
    if (strncmp(operation, "PREP ", 5) == 0) {
        *kind = BENCH_PREP;
        size = operation + 5;
    } else if (strncmp(operation, "READ ", 5) == 0) {
        *kind = BENCH_READ;
        size = operation + 5;
    } else if (strncmp(operation, "DEL ", 4) == 0) {
        *kind = BENCH_DEL;
        size = operation + 4;
    } else {
        return false;
    }
    if (strcmp(size, "64") == 0) {
        *kib = 64U;
    } else if (strcmp(size, "512") == 0) {
        *kib = 512U;
    } else if (strcmp(size, "1024") == 0) {
        *kib = 1024U;
    } else {
        return false;
    }
    return true;
}

static void bench_path(char *path, size_t capacity, uint32_t kib)
{
    snprintf(path, capacity, BENCH_DIRECTORY "/e0-%" PRIu32 ".bin", kib);
}

/* xorshift32, little-endian words. The state carries across chunks. */
static void fill_pattern(uint8_t *bytes, size_t size, uint32_t *state)
{
    for (size_t i = 0; i < size; i += 4U) {
        uint32_t x = *state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        *state = x;
        bytes[i] = (uint8_t)x;
        bytes[i + 1U] = (uint8_t)(x >> 8);
        bytes[i + 2U] = (uint8_t)(x >> 16);
        bytes[i + 3U] = (uint8_t)(x >> 24);
    }
}

static void feed_watchdog(uint32_t chunk_index)
{
    if (chunk_index % BENCH_CHUNKS_PER_FEED == 0U) {
        esp_task_wdt_reset();
    }
}

static esp_err_t prepare(const char *path, uint32_t bytes, bench_result_t *result)
{
    if (roundie_app_runtime_busy()) {
        /* A Flash write stalls the cache that native code runs from. */
        return ESP_ERR_INVALID_STATE;
    }
    if (!result->usage || result->total < result->used ||
        result->total - result->used < (size_t)bytes + BENCH_RESERVE) {
        return ESP_ERR_NO_MEM;
    }
    if (roundie_io_mkdir(BENCH_DIRECTORY, 0700) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    int64_t started = esp_timer_get_time();
    int descriptor = roundie_io_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (descriptor < 0) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_OK;
    uint32_t state = BENCH_SEED;
    for (uint32_t offset = 0; offset < bytes && error == ESP_OK; offset += BENCH_CHUNK) {
        fill_pattern(chunk, BENCH_CHUNK, &state);
        if (roundie_io_write(descriptor, chunk, BENCH_CHUNK) != (ssize_t)BENCH_CHUNK) {
            error = ESP_FAIL;
        }
        feed_watchdog(offset / BENCH_CHUNK);
    }
    if (error == ESP_OK && roundie_io_fsync(descriptor) != 0) {
        error = ESP_FAIL;
    }
    if (roundie_io_close(descriptor) != 0 && error == ESP_OK) {
        error = ESP_FAIL;
    }
    if (error != ESP_OK) {
        roundie_io_unlink(path);
    }
    result->write_us = esp_timer_get_time() - started;
    return error;
}

static esp_err_t measure(const char *path, uint32_t bytes, bench_result_t *result)
{
    if (!roundie_storage_available()) {
        return ESP_ERR_INVALID_STATE;
    }
    int64_t started = esp_timer_get_time();
    int descriptor = roundie_io_open(path, O_RDONLY, 0);
    if (descriptor < 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    struct stat info;
    if (roundie_io_fstat(descriptor, &info) != 0 || info.st_size != (off_t)bytes) {
        roundie_io_close(descriptor);
        return ESP_ERR_INVALID_SIZE;
    }
    psa_hash_operation_t hash = psa_hash_operation_init();
    esp_err_t error = ESP_OK;
    int64_t sha_started = esp_timer_get_time();
    if (psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        error = ESP_FAIL;
    }
    result->sha_us += esp_timer_get_time() - sha_started;
    for (uint32_t offset = 0; offset < bytes && error == ESP_OK; offset += BENCH_CHUNK) {
        int64_t chunk_started = esp_timer_get_time();
        ssize_t count = roundie_io_read(descriptor, chunk, BENCH_CHUNK);
        int64_t read_done = esp_timer_get_time();
        if (count != (ssize_t)BENCH_CHUNK) {
            error = ESP_FAIL;
            break;
        }
        if (psa_hash_update(&hash, chunk, BENCH_CHUNK) != PSA_SUCCESS) {
            error = ESP_FAIL;
        }
        int64_t hash_done = esp_timer_get_time();
        result->read_us += read_done - chunk_started;
        result->sha_us += hash_done - read_done;
        if (hash_done - chunk_started > result->chunk_max_us) {
            result->chunk_max_us = hash_done - chunk_started;
        }
        feed_watchdog(offset / BENCH_CHUNK);
    }
    uint8_t digest[32];
    size_t digest_size = 0;
    sha_started = esp_timer_get_time();
    if (error == ESP_OK &&
        (psa_hash_finish(&hash, digest, sizeof(digest), &digest_size) != PSA_SUCCESS || digest_size != 32U)) {
        error = ESP_FAIL;
    }
    result->sha_us += esp_timer_get_time() - sha_started;
    psa_hash_abort(&hash);
    if (roundie_io_close(descriptor) != 0 && error == ESP_OK) {
        error = ESP_FAIL;
    }
    result->total_us = esp_timer_get_time() - started;
    if (error == ESP_OK) {
        for (unsigned i = 0; i < 32U; i++) {
            snprintf(result->digest + i * 2U, 3, "%02x", digest[i]);
        }
    }
    return error;
}

/* ---- XREAD/XWRITE: E0 follow-up stall experiments (docs/baseline/e0-1.85b.md §10).
 * "X<READ|WRITE> <kib> <chunk> <yield_ticks> <W|C0|C1>": the same file and
 * pattern as PREP/READ, in chunks of <chunk> bytes, with vTaskDelay(yield)
 * after each chunk, run in the system worker (W) or in a helper task of the
 * worker's priority pinned to core 0 or 1 (C0/C1) while the worker waits.
 * L/L0: a helper below the GUI (priority 0), unpinned or pinned to core 0;
 * the worker answers at once and keeps serving commands, and
 * "FSBENCH XRESULT" collects the reply once the helper has finished. */
#define X_CHUNK_MIN 512U
#define X_CHUNK_MAX (32U * 1024U)
#define X_YIELD_MAX 10U
#define X_FEED_BYTES (64U * 1024U)
#define X_HELPER_STACK 8192U
#define X_HELPER_TIMEOUT_US (60LL * 1000000LL)
#define X_LOW_PRIORITY 0U

typedef struct {
    bool write;
    uint32_t bytes;
    uint32_t chunk;
    uint32_t yield_ticks;
    int core; /* -1: in the system worker, or unpinned when low */
    bool low;
    bool feed;
    uint8_t *buffer;
    char path[48];
    TaskHandle_t waiter;
    esp_err_t error;
    int64_t io_us;
    int64_t sha_us;
    int64_t total_us;
    int64_t chunk_max_us;
    uint32_t on_core[2];
    uint32_t migrations;
    char digest[65];
    uint32_t kib;
    bool armed;
    bool mmap_remain;
    roundie_stall_report_t stall;
} x_job_t;

static x_job_t x_job;
static volatile bool x_helper_running;
static volatile bool x_low_result; /* a finished L/L0 job awaits XRESULT */

static bool parse_x(const char *text, x_job_t *job, uint32_t *kib)
{
    if (strncmp(text, "XREAD ", 6) == 0) {
        job->write = false;
        text += 6;
    } else if (strncmp(text, "XWRITE ", 7) == 0) {
        job->write = true;
        text += 7;
    } else {
        return false;
    }
    unsigned size = 0;
    unsigned chunk_bytes = 0;
    unsigned yield_ticks = 0;
    char where[3] = {0};
    int consumed = 0;
    if (sscanf(text, "%u %u %u %2s%n", &size, &chunk_bytes, &yield_ticks, where, &consumed) != 4 ||
        text[consumed] != '\0') {
        return false;
    }
    if (size != 64U && size != 512U && size != 1024U) {
        return false;
    }
    if (chunk_bytes < X_CHUNK_MIN || chunk_bytes > X_CHUNK_MAX || (chunk_bytes & (chunk_bytes - 1U)) != 0U ||
        yield_ticks > X_YIELD_MAX) {
        return false;
    }
    if (strcmp(where, "W") == 0) {
        job->core = -1;
    } else if (strcmp(where, "C0") == 0) {
        job->core = 0;
    } else if (strcmp(where, "C1") == 0) {
        job->core = 1;
    } else if (strcmp(where, "L") == 0) {
        job->core = -1;
        job->low = true;
    } else if (strcmp(where, "L0") == 0) {
        job->core = 0;
        job->low = true;
    } else {
        return false;
    }
    *kib = size;
    job->chunk = chunk_bytes;
    job->yield_ticks = yield_ticks;
    return true;
}

static void x_execute(x_job_t *job)
{
    int64_t started = esp_timer_get_time();
    int previous_core = -1;
    int descriptor = roundie_io_open(job->path, job->write ? (O_WRONLY | O_CREAT | O_TRUNC) : O_RDONLY, 0600);
    if (descriptor < 0) {
        job->error = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        return;
    }
    struct stat info;
    if (!job->write && (roundie_io_fstat(descriptor, &info) != 0 || info.st_size != (off_t)job->bytes)) {
        roundie_io_close(descriptor);
        job->error = ESP_ERR_INVALID_SIZE;
        return;
    }
    psa_hash_operation_t hash = psa_hash_operation_init();
    if (!job->write && psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        job->error = ESP_FAIL;
    }
    uint32_t state = BENCH_SEED;
    for (uint32_t offset = 0; offset < job->bytes && job->error == ESP_OK; offset += job->chunk) {
        int core = xPortGetCoreID();
        job->on_core[core]++;
        if (previous_core >= 0 && core != previous_core) {
            job->migrations++;
        }
        previous_core = core;
        int64_t chunk_started = esp_timer_get_time();
        if (job->write) {
            fill_pattern(job->buffer, job->chunk, &state);
            int64_t io_started = esp_timer_get_time();
            if (roundie_io_write(descriptor, job->buffer, job->chunk) != (ssize_t)job->chunk) {
                job->error = ESP_FAIL;
            }
            job->io_us += esp_timer_get_time() - io_started;
        } else {
            ssize_t count = roundie_io_read(descriptor, job->buffer, job->chunk);
            int64_t read_done = esp_timer_get_time();
            job->io_us += read_done - chunk_started;
            if (count != (ssize_t)job->chunk || psa_hash_update(&hash, job->buffer, job->chunk) != PSA_SUCCESS) {
                job->error = ESP_FAIL;
            }
            job->sha_us += esp_timer_get_time() - read_done;
        }
        int64_t chunk_us = esp_timer_get_time() - chunk_started;
        if (chunk_us > job->chunk_max_us) {
            job->chunk_max_us = chunk_us;
        }
        if (job->feed && (offset + job->chunk) % X_FEED_BYTES == 0U) {
            esp_task_wdt_reset();
        }
        if (job->yield_ticks != 0U) {
            vTaskDelay(job->yield_ticks);
        }
    }
    if (job->write && job->error == ESP_OK) {
        int64_t sync_started = esp_timer_get_time();
        if (roundie_io_fsync(descriptor) != 0) {
            job->error = ESP_FAIL;
        }
        job->io_us += esp_timer_get_time() - sync_started;
    }
    if (roundie_io_close(descriptor) != 0 && job->error == ESP_OK) {
        job->error = ESP_FAIL;
    }
    if (job->write && job->error != ESP_OK) {
        roundie_io_unlink(job->path);
    }
    if (!job->write) {
        uint8_t digest[32];
        size_t digest_size = 0;
        if (job->error == ESP_OK &&
            (psa_hash_finish(&hash, digest, sizeof(digest), &digest_size) != PSA_SUCCESS || digest_size != 32U)) {
            job->error = ESP_FAIL;
        }
        psa_hash_abort(&hash);
        if (job->error == ESP_OK) {
            for (unsigned i = 0; i < 32U; i++) {
                snprintf(job->digest + i * 2U, 3, "%02x", digest[i]);
            }
        }
    }
    job->total_us = esp_timer_get_time() - started;
}

static void x_helper(void *argument)
{
    x_job_t *job = argument;
    roundie_storage_guest_set();
    x_execute(job);
    roundie_storage_guest_clear();
    if (job->low) {
        roundie_stall_disarm(&job->stall);
        heap_caps_free(job->buffer);
        job->buffer = NULL;
        x_low_result = true;
        x_helper_running = false;
        vTaskDelete(NULL);
    }
    TaskHandle_t waiter = job->waiter;
    x_helper_running = false;
    xTaskNotifyGive(waiter);
    vTaskDelete(NULL);
}

/* Runs the job where requested; the worker keeps feeding its watchdog. */
static esp_err_t x_run(x_job_t *job)
{
    if (job->core < 0 && !job->low) {
        job->feed = true;
        x_execute(job);
        return job->error;
    }
    job->feed = false;
    job->waiter = xTaskGetCurrentTaskHandle();
    x_helper_running = true;
    UBaseType_t priority = job->low ? X_LOW_PRIORITY : uxTaskPriorityGet(NULL);
    BaseType_t core = job->core < 0 ? tskNO_AFFINITY : job->core;
    if (xTaskCreatePinnedToCore(x_helper, "fsbench_x", X_HELPER_STACK, job, priority, NULL, core) != pdPASS) {
        x_helper_running = false;
        return ESP_ERR_NO_MEM;
    }
    if (job->low) {
        return ESP_OK;
    }
    int64_t deadline = esp_timer_get_time() + X_HELPER_TIMEOUT_US;
    while (x_helper_running) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        esp_task_wdt_reset();
        if (x_helper_running && esp_timer_get_time() > deadline) {
            /* The helper still owns the job; later X commands are refused. */
            return ESP_ERR_TIMEOUT;
        }
    }
    return job->error;
}

static void x_reply(const char *id, esp_err_t error, const x_job_t *job)
{
    size_t total = 0;
    size_t used = 0;
    bool usage = roundie_storage_usage(&total, &used);
    const roundie_stall_report_t *stall = &job->stall;
    static char response[900];
    int length = snprintf(response, sizeof(response),
        "\n!RP1 %s %d {\"format\":1,\"fsbench\":\"%s\",\"kib\":%" PRIu32 ",\"chunk\":%" PRIu32
        ",\"yield\":%" PRIu32 ",\"core\":%d,\"low\":%u,\"io_us\":%" PRId64 ",\"sha_us\":%" PRId64
        ",\"total_us\":%" PRId64 ",\"chunk_max_us\":%" PRId64 ",\"on_core\":[%" PRIu32 ",%" PRIu32
        "],\"migrations\":%" PRIu32 ",\"mmap_remain\":%u,\"probes_armed\":%u,\"gui\":[%" PRIu32 ",%" PRIu32
        ",%" PRIu32 "],\"probes\":[",
        id, (int)error, job->write ? "XWRITE" : "XREAD", job->kib, job->chunk, job->yield_ticks, job->core,
        job->low ? 1U : 0U, job->io_us, job->sha_us, job->total_us, job->chunk_max_us, job->on_core[0],
        job->on_core[1], job->migrations, job->mmap_remain ? 1U : 0U, job->armed ? 1U : 0U,
        stall->gui_iterations, stall->gui_gap_max_us, stall->gui_late_max_us);
    for (unsigned i = 0; i < ROUNDIE_STALL_PROBES && length > 0 && (size_t)length < sizeof(response); i++) {
        length += snprintf(response + length, sizeof(response) - (size_t)length, "%s[%u,%u,%" PRIu32 ",%" PRIu32 "]",
            i == 0U ? "" : ",", stall->probe[i].core, stall->probe[i].priority, stall->probe[i].wakes,
            stall->probe[i].gap_max_us);
    }
    if (length > 0 && (size_t)length < sizeof(response)) {
        length += snprintf(response + length, sizeof(response) - (size_t)length,
            "],\"capacity\":[%u,%zu,%zu],\"sha256\":\"%s\"}\n", usage ? 1U : 0U, total, used, job->digest);
    }
    if (length > 0 && (size_t)length < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
    }
}

/* "XRESULT": the reply of a finished L/L0 job, once; 259 while it runs,
 * 261 when there is none. */
static void x_result_command(const char *id, int parsed)
{
    esp_err_t error = parsed;
    if (error == ESP_OK && x_helper_running) {
        error = ESP_ERR_INVALID_STATE;
    } else if (error == ESP_OK && !x_low_result) {
        error = ESP_ERR_NOT_FOUND;
    }
    if (error != ESP_OK) {
        char response[48];
        int length = snprintf(response, sizeof(response), "\n!RP1 %s %d {\"format\":1}\n", id, (int)error);
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
        return;
    }
    x_low_result = false;
    x_reply(id, x_job.error, &x_job);
}

static void x_command(const char *operation, const char *id, int parsed)
{
    uint32_t kib = 0;
    esp_err_t error = parsed;
    if (x_helper_running) {
        error = ESP_ERR_INVALID_STATE;
    }
    x_job_t *job = &x_job;
    if (error == ESP_OK) {
        memset(job, 0, sizeof(*job));
        x_low_result = false;
        if (!parse_x(operation, job, &kib)) {
            error = ESP_ERR_INVALID_ARG;
        }
    }
    if (x_helper_running) {
        /* The running helper owns x_job: reply without touching it. */
        char response[48];
        int length = snprintf(response, sizeof(response), "\n!RP1 %s %d {\"format\":1}\n", id, (int)error);
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
        return;
    }
    job->kib = kib;
    job->bytes = kib * 1024U;
    bench_path(job->path, sizeof(job->path), kib);
    size_t total = 0;
    size_t used = 0;
    if (error == ESP_OK && (!roundie_app_runtime_allowed() || !roundie_storage_available())) {
        error = ESP_ERR_INVALID_STATE;
    }
    if (error == ESP_OK) {
        bool usage = roundie_storage_usage(&total, &used);
        if (job->write && roundie_app_runtime_busy()) {
            /* As PREP: no Flash write while native code runs. */
            error = ESP_ERR_INVALID_STATE;
        } else if (job->write && (!usage || total < used || total - used < (size_t)job->bytes + BENCH_RESERVE)) {
            error = ESP_ERR_NO_MEM;
        } else if (job->write && roundie_io_mkdir(BENCH_DIRECTORY, 0700) != 0 && errno != EEXIST) {
            error = ESP_FAIL;
        }
    }
    if (error == ESP_OK) {
        job->buffer = heap_caps_malloc(job->chunk, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (job->buffer == NULL) {
            error = ESP_ERR_NO_MEM;
        }
    }
    job->mmap_remain = flash_mmap_remain();
    if (error == ESP_OK) {
        job->armed = roundie_stall_arm();
        error = x_run(job);
        if (job->low && error == ESP_OK) {
            /* The helper disarms, frees the buffer and leaves the result. */
            char response[64];
            int length = snprintf(response, sizeof(response), "\n!RP1 %s 0 {\"format\":1,\"started\":1}\n", id);
            usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
            return;
        }
        roundie_stall_disarm(&job->stall);
        if (error != ESP_ERR_TIMEOUT) {
            heap_caps_free(job->buffer);
            job->buffer = NULL;
        }
    }
    x_reply(id, error, job);
}

/* FSBENCH SMALL <rounds>: the storage service's small-file write path
 * (components/roundie_elf/storage4.c: open a temporary, write, fsync, close,
 * rename over the file), then a read and an unlink, each step timed in this
 * task. Finds which LittleFS call the occasional slow operation of the
 * diagnostic application spends its time in, and whether that recurs at a
 * fixed period. Measurement only (development images). */
#define SMALL_STEPS 7U
#define SMALL_SLOW_US 100000
#define SMALL_SLOW_LIST 12U
#define SMALL_BYTES 512U

typedef struct {
    uint32_t rounds;
    int64_t max_us[SMALL_STEPS];
    uint32_t max_round[SMALL_STEPS];
    int64_t round_max_us;
    uint32_t slow;
    uint32_t slow_round[SMALL_SLOW_LIST];
    uint8_t slow_step[SMALL_SLOW_LIST];
} small_result_t;

static void small_step(small_result_t *result, unsigned step, uint32_t round, int64_t started, int64_t *slowest,
                       unsigned *slowest_step)
{
    int64_t took = esp_timer_get_time() - started;
    if (took > result->max_us[step]) {
        result->max_us[step] = took;
        result->max_round[step] = round;
    }
    if (took > *slowest) {
        *slowest = took;
        *slowest_step = step;
    }
}

static esp_err_t small_run(uint32_t rounds, small_result_t *result)
{
    static const char directory[] = BENCH_DIRECTORY "/small";
    static const char temporary[] = BENCH_DIRECTORY "/small/f.bin.tmp";
    static const char path[] = BENCH_DIRECTORY "/small/f.bin";
    if (roundie_io_mkdir(BENCH_DIRECTORY, 0700) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    if (roundie_io_mkdir(directory, 0700) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    uint32_t state = BENCH_SEED;
    for (uint32_t round = 0; round < rounds; round++) {
        feed_watchdog(round);
        fill_pattern(chunk, SMALL_BYTES, &state);
        int64_t round_started = esp_timer_get_time();
        int64_t slowest = 0;
        unsigned slowest_step = 0;
        int64_t started = esp_timer_get_time();
        int file = roundie_io_open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        small_step(result, 0, round, started, &slowest, &slowest_step);
        if (file < 0) {
            return ESP_FAIL;
        }
        started = esp_timer_get_time();
        bool ok = roundie_io_write_exact(file, chunk, SMALL_BYTES);
        small_step(result, 1, round, started, &slowest, &slowest_step);
        started = esp_timer_get_time();
        ok = roundie_io_fsync(file) == 0 && ok;
        small_step(result, 2, round, started, &slowest, &slowest_step);
        started = esp_timer_get_time();
        ok = roundie_io_close(file) == 0 && ok;
        small_step(result, 3, round, started, &slowest, &slowest_step);
        started = esp_timer_get_time();
        ok = ok && roundie_io_rename(temporary, path) == 0;
        small_step(result, 4, round, started, &slowest, &slowest_step);
        if (!ok) {
            return ESP_FAIL;
        }
        started = esp_timer_get_time();
        file = roundie_io_open(path, O_RDONLY, 0);
        ok = file >= 0 && roundie_io_read_exact(file, chunk, SMALL_BYTES);
        if (file >= 0) {
            roundie_io_close(file);
        }
        small_step(result, 5, round, started, &slowest, &slowest_step);
        started = esp_timer_get_time();
        ok = ok && roundie_io_unlink(path) == 0;
        small_step(result, 6, round, started, &slowest, &slowest_step);
        if (!ok) {
            return ESP_FAIL;
        }
        int64_t round_us = esp_timer_get_time() - round_started;
        if (round_us > result->round_max_us) {
            result->round_max_us = round_us;
        }
        if (round_us > SMALL_SLOW_US) {
            if (result->slow < SMALL_SLOW_LIST) {
                result->slow_round[result->slow] = round;
                result->slow_step[result->slow] = (uint8_t)slowest_step;
            }
            result->slow++;
        }
        result->rounds = round + 1U;
    }
    roundie_io_rmdir(directory);
    return ESP_OK;
}

static void small_command(const char *text, const char *id, int parsed)
{
    char *end = NULL;
    unsigned long rounds = strtoul(text, &end, 10);
    esp_err_t error = parsed;
    if (error == ESP_OK && (end == text || *end != '\0' || rounds == 0 || rounds > 2000)) {
        error = ESP_ERR_INVALID_ARG;
    }
    if (error == ESP_OK && (!roundie_app_runtime_allowed() || roundie_app_runtime_busy())) {
        error = ESP_ERR_INVALID_STATE;
    }
    static small_result_t result;
    memset(&result, 0, sizeof(result));
    if (error == ESP_OK) {
        error = small_run((uint32_t)rounds, &result);
    }
    static char response[600];
    int length = snprintf(response, sizeof(response),
        "\n!RP1 %s %d {\"format\":1,\"fsbench\":\"SMALL\",\"rounds\":%" PRIu32 ",\"round_max_us\":%" PRId64
        ",\"slow\":%" PRIu32 ",\"steps\":[\"open\",\"write\",\"fsync\",\"close\",\"rename\",\"read\",\"unlink\"],\"max_us\":[",
        id, (int)error, result.rounds, result.round_max_us, result.slow);
    for (unsigned i = 0; i < SMALL_STEPS && length > 0 && (size_t)length < sizeof(response); i++) {
        length += snprintf(response + length, sizeof(response) - (size_t)length, "%s%" PRId64, i == 0U ? "" : ",",
                           result.max_us[i]);
    }
    for (unsigned i = 0; i < SMALL_STEPS && length > 0 && (size_t)length < sizeof(response); i++) {
        length += snprintf(response + length, sizeof(response) - (size_t)length, "%s%" PRIu32,
                           i == 0U ? "],\"max_round\":[" : ",", result.max_round[i]);
    }
    uint32_t listed = result.slow < SMALL_SLOW_LIST ? result.slow : SMALL_SLOW_LIST;
    for (uint32_t i = 0; i < listed && length > 0 && (size_t)length < sizeof(response); i++) {
        length += snprintf(response + length, sizeof(response) - (size_t)length, "%s[%" PRIu32 ",%u]",
                           i == 0U ? "],\"slow_rounds\":[" : ",", result.slow_round[i], result.slow_step[i]);
    }
    if (length > 0 && (size_t)length < sizeof(response)) {
        length += snprintf(response + length, sizeof(response) - (size_t)length, "%s]}\n",
                           listed == 0U ? "],\"slow_rounds\":[" : "");
    }
    if (length > 0 && (size_t)length < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
    }
}

bool roundie_storage_bench_command(const char *operation, const char *id, int parsed)
{
    if (strncmp(operation, "FSBENCH ", 8) != 0) {
        return false;
    }
    if (strncmp(operation + 8, "SMALL ", 6) == 0) {
        small_command(operation + 14, id, parsed);
        return true;
    }
    if (strcmp(operation + 8, "XRESULT") == 0) {
        x_result_command(id, parsed);
        return true;
    }
    if (operation[8] == 'X') {
        x_command(operation + 8, id, parsed);
        return true;
    }
    if (x_helper_running) {
        /* PREP/READ/DEL would race the helper on the same file. */
        char response[48];
        int length = snprintf(response, sizeof(response), "\n!RP1 %s %d {\"format\":1}\n", id,
                              (int)ESP_ERR_INVALID_STATE);
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
        return true;
    }
    bench_operation_t kind = BENCH_READ;
    uint32_t kib = 0;
    esp_err_t error = parsed;
    if (error == ESP_OK && !parse(operation + 8, &kind, &kib)) {
        error = ESP_ERR_INVALID_ARG;
    }
    static bench_result_t result;
    memset(&result, 0, sizeof(result));
    result.bytes = kib * 1024U;
    char path[48];
    bench_path(path, sizeof(path), kib);
    if (error == ESP_OK && !roundie_app_runtime_allowed()) {
        error = ESP_ERR_INVALID_STATE;
    }
    if (error == ESP_OK) {
        result.usage = roundie_storage_usage(&result.total, &result.used);
        if (kind == BENCH_PREP) {
            error = prepare(path, result.bytes, &result);
        } else if (kind == BENCH_READ) {
            error = measure(path, result.bytes, &result);
        } else if (roundie_app_runtime_busy()) {
            error = ESP_ERR_INVALID_STATE;
        } else if (roundie_io_unlink(path) != 0) {
            error = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        }
        if (kind != BENCH_READ) {
            result.usage = roundie_storage_usage(&result.total, &result.used);
        }
    }
    static const char *const names[] = {"PREP", "READ", "DEL"};
    static char response[400];
    int length = snprintf(response, sizeof(response),
        "\n!RP1 %s %d {\"format\":1,\"fsbench\":\"%s\",\"kib\":%" PRIu32 ",\"bytes\":%" PRIu32
        ",\"write_us\":%" PRId64 ",\"read_us\":%" PRId64 ",\"sha_us\":%" PRId64 ",\"total_us\":%" PRId64
        ",\"chunk\":%u,\"chunk_max_us\":%" PRId64 ",\"capacity\":[%u,%zu,%zu],\"sha256\":\"%s\"}\n",
        id, (int)error, names[kind], kib, result.bytes, result.write_us, result.read_us, result.sha_us,
        result.total_us, BENCH_CHUNK, result.chunk_max_us, result.usage ? 1U : 0U, result.total, result.used,
        result.digest);
    if (length > 0 && (size_t)length < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
    }
    return true;
}
#else
bool roundie_storage_bench_command(const char *operation, const char *id, int parsed)
{
    (void)operation;
    (void)id;
    (void)parsed;
    return false;
}
#endif
