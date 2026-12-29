#include "elf_diagnostics.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_DEV_ELF
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "psa/crypto.h"
#include "roundie_elf.h"
#include "roundie_elf_deadline.h"
#include "roundie_package_format.h"
#include "rep/rep4_storage.h"
#include "roundie_app_ui.h"
#include "roundie_ota_protocol.h"
#include "roundie_bounded_io.h"
#include "app_runtime.h"

#ifndef DEVELOPMENT_DIRECTORY
#define DEVELOPMENT_DIRECTORY "/storage/dev"
#endif
#define TEMPORARY_ELF DEVELOPMENT_DIRECTORY "/.hello.part"
#define STAGED_ELF DEVELOPMENT_DIRECTORY "/hello.elf"

/* io_worker is the sole staging/VFS owner (docs/storage-io.md). No open file
 * or worker accesses relocated code. StorageManager retains mount ownership. */
static int file = -1;
static uint32_t session;
static size_t received;
static size_t total;
static uint8_t expected[32];
static int64_t deadline;
static char last_error[ROUNDIE_ELF_ERROR_SIZE];
static bool permitted;

bool roundie_elf_transfer_busy(void)
{
    return file >= 0;
}

static void abort_transfer(void)
{
    if (file >= 0) {
        roundie_io_close(file);
        file = -1;
        roundie_io_unlink(TEMPORARY_ELF);
    }
    session = 0;
    received = 0;
    total = 0;
}

void roundie_elf_poll(int64_t now_us)
{
    permitted = roundie_app_runtime_admit();
    if (file >= 0 && (!permitted || now_us >= deadline)) {
        snprintf(last_error, sizeof(last_error), "transfer-cancelled-or-expired");
        abort_transfer();
    }
}

static uint8_t *read_candidate(const char *path, size_t *size, const uint8_t digest[32])
{
    struct stat info;
    int descriptor = roundie_io_open(path, O_RDONLY, 0);
    uint8_t *bytes = NULL;
    if (descriptor < 0) {
        goto failed;
    }
    if (roundie_io_fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 52 ||
        info.st_size > ROUNDIE_ELF_MAX_FILE) {
        goto failed;
    }
    *size = (size_t)info.st_size;
    bytes = heap_caps_malloc(*size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (bytes == NULL) {
        goto failed;
    }
    if (!roundie_io_read_exact(descriptor, bytes, *size)) {
        goto failed;
    }
    int closed = roundie_io_close(descriptor);
    descriptor = -1;
    if (closed != 0) {
        goto failed;
    }
    uint8_t actual[32];
    size_t actual_size = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, bytes, *size, actual, sizeof(actual), &actual_size) != PSA_SUCCESS ||
        actual_size != 32 || memcmp(actual, digest, 32) != 0) {
        snprintf(last_error, sizeof(last_error), "integrity-SHA256");
        goto failed;
    }
    roundie_elf_info_t candidate;
    if (!roundie_elf_validate(bytes, *size, &candidate, last_error)) {
        goto failed;
    }
    return bytes;
failed:
    if (descriptor >= 0) {
        roundie_io_close(descriptor);
    }
    heap_caps_free(bytes);
    if (last_error[0] == '\0') {
        snprintf(last_error, sizeof(last_error), "candidate-read-or-allocation");
    }
    return NULL;
}

static esp_err_t operate(const roundie_ota_command_t *command, bool start)
{
    if (command->operation == ROUNDIE_OTA_STATUS) {
        return ESP_OK;
    }
    if (command->operation == ROUNDIE_OTA_ABORT) {
        if (file < 0 || session != command->session) {
            return ESP_ERR_INVALID_STATE;
        }
        abort_transfer();
        return ESP_OK;
    }
    if (!permitted || roundie_elf_busy()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (command->operation == ROUNDIE_OTA_BEGIN) {
        if (file >= 0 || command->size < 52 || command->size > ROUNDIE_ELF_MAX_FILE) {
            return ESP_ERR_INVALID_SIZE;
        }
        last_error[0] = '\0';
        if (roundie_io_mkdir(DEVELOPMENT_DIRECTORY, 0700) != 0 && errno != EEXIST) {
            return ESP_FAIL;
        }
        /* Explicit BEGIN cleans only our interrupted temporary file. */
        if (roundie_io_unlink(TEMPORARY_ELF) != 0 && errno != ENOENT) {
            return ESP_FAIL;
        }
        file = roundie_io_open(TEMPORARY_ELF, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (file < 0) {
            return ESP_FAIL;
        }
        session = command->session;
        total = command->size;
        received = 0;
        memcpy(expected, command->digest, 32);
        deadline = esp_timer_get_time() + 10000000;
        return ESP_OK;
    }
    if (command->operation == ROUNDIE_OTA_ACTIVATE) { /* RE1 spelling: RUN */
        if (file >= 0) {
            return ESP_ERR_INVALID_STATE;
        }
        last_error[0] = '\0';
        size_t size = 0;
        uint8_t *bytes = read_candidate(STAGED_ELF, &size, command->digest);
        if (bytes == NULL) {
            return ESP_ERR_INVALID_ARG;
        }
        /* A development ELF of ABI 4 gets one shared private directory. */
        roundie_elf_storage4_bind(start ? ROUNDIE_APP_DATA_DIRECTORY "/dev-elf" : NULL);
        roundie_elf_deadline4_bind(NULL, NULL); /* not a package */
        esp_err_t error = start ? roundie_elf_start(bytes, size) : roundie_elf_submit(bytes, size);
        if (error != ESP_OK) {
            heap_caps_free(bytes);
        }
        return error;
    }
    if (file < 0 || command->session != session) {
        return ESP_ERR_INVALID_STATE;
    }
    if (command->operation == ROUNDIE_OTA_DATA) {
        if (command->offset != received || command->size == 0 || command->size > total - received) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (roundie_io_write(file, command->data, command->size) != (ssize_t)command->size) {
            abort_transfer();
            return ESP_FAIL;
        }
        received += command->size;
        deadline = esp_timer_get_time() + 10000000;
        return ESP_OK;
    }
    if (command->operation == ROUNDIE_OTA_END) {
        if (received != total) {
            return ESP_ERR_INVALID_SIZE;
        }
        int synced = roundie_io_fsync(file);
        int closed = roundie_io_close(file);
        file = -1;
        size_t size = 0;
        uint8_t *bytes = synced == 0 && closed == 0 ? read_candidate(TEMPORARY_ELF, &size, expected) : NULL;
        esp_err_t error = ESP_ERR_INVALID_ARG;
        if (bytes != NULL && size == total && roundie_io_rename(TEMPORARY_ELF, STAGED_ELF) == 0) {
            error = ESP_OK;
        }
        heap_caps_free(bytes);
        if (error != ESP_OK) {
            roundie_io_unlink(TEMPORARY_ELF);
        }
        session = 0;
        received = 0;
        total = 0;
        return error;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static bool decimal(const char **text, uint32_t *value)
{
    *value = 0;
    const char *p = *text;
    if (*p < '0' || *p > '9') {
        return false;
    }
    while (*p >= '0' && *p <= '9') {
        uint32_t digit = (uint32_t)(*p - '0');
        if (*value > (UINT32_MAX - digit) / 10) {
            return false;
        }
        *value = *value * 10 + digit;
        p++;
    }
    *text = p;
    return true;
}

/* HOLD <generation> <ms>: a system hold (docs/device-services.md section 8.4
 * step 6) released by a timer after <ms>, so that T_ack and UNLOAD_BLOCKED
 * can be measured on a board, where no service takes holds yet. Development
 * builds only; one test hold at a time. */
static esp_timer_handle_t hold_timer;
static _Atomic uint32_t hold_generation; /* esp_timer task and the command task */

static void hold_expired(void *argument)
{
    (void)argument;
    roundie_elf_hold_release(hold_generation);
    hold_generation = 0;
}

static esp_err_t hold_command(const char *argument)
{
    uint32_t generation;
    uint32_t milliseconds;
    if (!decimal(&argument, &generation) || generation == 0 || *argument != ' ') {
        return ESP_ERR_INVALID_ARG;
    }
    argument++;
    if (!decimal(&argument, &milliseconds) || *argument != '\0' || milliseconds == 0 || milliseconds > 60000U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (hold_timer == NULL) {
        const esp_timer_create_args_t arguments = {.callback = hold_expired, .name = "re1_hold"};
        esp_err_t error = esp_timer_create(&arguments, &hold_timer);
        if (error != ESP_OK) {
            return error;
        }
    }
    if (hold_generation != 0 || esp_timer_is_active(hold_timer)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!roundie_elf_hold_acquire(generation)) {
        return ESP_ERR_INVALID_STATE;
    }
    hold_generation = generation;
    esp_err_t error = esp_timer_start_once(hold_timer, (uint64_t)milliseconds * 1000U);
    if (error != ESP_OK) {
        roundie_elf_hold_release(generation);
        hold_generation = 0;
    }
    return error;
}

static esp_err_t runtime_command(const char *operation)
{
    if (strcmp(operation, "RESOURCES") == 0) {
        return ESP_OK;
    }
    if (strncmp(operation, "HOLD ", 5) == 0) {
        return hold_command(operation + 5);
    }
    static const char *const names[] = {"SUSPEND ", "RESUME ", "STOP ", "UNLOAD ", "EVENT "};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        size_t length = strlen(names[i]);
        if (strncmp(operation, names[i], length) != 0) {
            continue;
        }
        const char *argument = operation + length;
        uint32_t generation;
        if (!decimal(&argument, &generation) || generation == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        if (i == 4) {
            uint32_t value;
            if (*argument != ' ') {
                return ESP_ERR_INVALID_ARG;
            }
            argument++;
            if (!decimal(&argument, &value) || *argument != '\0') {
                return ESP_ERR_INVALID_ARG;
            }
            return roundie_elf_post(generation, value);
        }
        if (*argument != '\0') {
            return ESP_ERR_INVALID_ARG;
        }
        return roundie_elf_control(generation, (roundie_elf_control_t)(i + 1));
    }
    return ESP_ERR_INVALID_ARG;
}

static esp_err_t ui_command(const char *operation)
{
    if (strcmp(operation, "UI STATUS") == 0) {
        return ESP_OK;
    }
    if (strncmp(operation, "UI PRESS ", 9) == 0) {
        const char *argument = operation + 9;
        uint32_t generation;
        uint32_t widget;
        if (!decimal(&argument, &generation) || *argument != ' ') {
            return ESP_ERR_INVALID_ARG;
        }
        argument++;
        if (!decimal(&argument, &widget) || *argument != '\0') {
            return ESP_ERR_INVALID_ARG;
        }
        return permitted && roundie_ui_input(generation, widget, REP3_ORIGIN_INJECTED) ?
            ESP_OK : ESP_ERR_INVALID_STATE;
    }
    /* UI VALUE <generation> <widget> <[-]value>: the GUI applies it as a touch. */
    if (strncmp(operation, "UI VALUE ", 9) == 0) {
        const char *argument = operation + 9;
        uint32_t generation;
        uint32_t widget;
        uint32_t magnitude;
        if (!decimal(&argument, &generation) || *argument != ' ') {
            return ESP_ERR_INVALID_ARG;
        }
        argument++;
        if (!decimal(&argument, &widget) || *argument != ' ') {
            return ESP_ERR_INVALID_ARG;
        }
        argument++;
        bool negative = *argument == '-';
        if (negative) {
            argument++;
        }
        if (!decimal(&argument, &magnitude) || *argument != '\0' ||
            magnitude > (uint32_t)REP_UI_SLIDER_RANGE_LIMIT) {
            return ESP_ERR_INVALID_ARG;
        }
        int32_t value = negative ? -(int32_t)magnitude : (int32_t)magnitude;
        return permitted && roundie_ui_inject_value(generation, widget, value) ?
            ESP_OK : ESP_ERR_INVALID_STATE;
    }
    return ESP_ERR_INVALID_ARG;
}

static void ui_reply(const char *id, esp_err_t error)
{
    roundie_ui_status_t ui;
    roundie_ui_status(&ui);
    /* Development-only, copied diagnostics. No LVGL inspection or pointers. */
    uint32_t values[] = {ui.generation, ui.view, ui.button, ui.widgets, ui.pending, ui.max_depth,
        ui.submitted, ui.applied, ui.failed, ui.rejected, ui.canceled, ui.input_accepted,
        ui.input_dropped, ui.input_rejected, ui.physical, ui.injected, ui.delivered,
        ui.latency_max_us, ui.enqueue_max_us, ui.create_max_us, ui.update_max_us,
        ui.teardown_us, ui.input_latency_max_us, ui.acquired, ui.released, ui.outstanding,
        ui.lvgl_bytes, ui.lvgl_peak, ui.flushes, ui.flush_errors, ui.last_widget, ui.text_hash,
        ui.foreground, ui.admitting, ui.pool_before, ui.pool_free, ui.realized_objects, ui.values,
        ui.rejected_full, ui.rejected_admission, ui.rejected_request, ui.reject_reason, ui.reject_depth,
        ui.reject_pump_age_us};
    char response[768];
    int length = snprintf(response, sizeof(response), "\n!RE1 %s %d {\"ui\":[", id, (int)error);
    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        if (length < 0 || (size_t)length >= sizeof(response)) {
            return;
        }
        int added = snprintf(response + length, sizeof(response) - (size_t)length,
                             "%s%" PRIu32, i == 0 ? "" : ",", values[i]);
        if (added < 0) {
            return;
        }
        length += added;
    }
    if (length < 0 || (size_t)length >= sizeof(response)) {
        return;
    }
    int added = snprintf(response + length, sizeof(response) - (size_t)length,
                         "],\"error\":%" PRId32 "}\n", ui.error);
    if (added > 0 && (size_t)(length + added) < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)(length + added), pdMS_TO_TICKS(100));
    }
}

/* Read-only callback budget counters (M9), separate from STATUS and UI STATUS
 * so neither frame grows. Instance counters, then boot totals, each in
 * roundie_elf_budget_t field order. */
static size_t budget_values(char *out, size_t capacity, const roundie_elf_budget_t *counters)
{
    uint32_t values[] = {counters->instance, counters->callbacks, counters->buckets[0],
        counters->buckets[1], counters->buckets[2], counters->buckets[3], counters->buckets[4],
        counters->callback_max_us, counters->latency_max_us, counters->queue_peak,
        counters->dropped, counters->coalesced, counters->rejected, counters->discarded};
    size_t length = 0;
    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        int added = snprintf(out + length, capacity - length, "%s%" PRIu32, i == 0 ? "" : ",", values[i]);
        if (added < 0 || (size_t)added >= capacity - length) {
            return 0;
        }
        length += (size_t)added;
    }
    return length;
}

static void budget_reply(const char *id, esp_err_t error)
{
    roundie_elf_budget_t instance;
    roundie_elf_budget_t boot;
    roundie_elf_budget(&instance, &boot);
    char current[192];
    char total[192];
    if (budget_values(current, sizeof(current), &instance) == 0 ||
        budget_values(total, sizeof(total), &boot) == 0) {
        return;
    }
    char response[512];
    int length = snprintf(response, sizeof(response), "\n!RE1 %s %d {\"budget\":[%s],\"boot\":[%s]}\n",
                          id, (int)error, current, total);
    if (length > 0 && (size_t)length < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
    }
}

#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
/* DISPATCH: the current instance's dispatch histograms (diagnostic option,
 * docs/performance-tracing.md section 10.9). Per kind: count, maximum, sum,
 * then the non-empty bins as [index,count]. Read after the instance stopped.
 * Snapshot and reply live in PSRAM; worst case every bin is non-empty. */
#define DISPATCH_RESPONSE (256U + ROUNDIE_DISPATCH_KINDS * ROUNDIE_DISPATCH_BINS * 18U)

static size_t dispatch_kind(char *out, size_t capacity, const roundie_dispatch_snapshot_t *snapshot,
                            roundie_dispatch_kind_t kind)
{
    const roundie_dispatch_summary_t *summary = &snapshot->summary[kind];
    int added = snprintf(out, capacity, "[%" PRIu32 ",%" PRIu32 ",%" PRIu64 ",[", summary->count, summary->max_us,
                         summary->sum_us);
    if (added < 0 || (size_t)added >= capacity) {
        return 0;
    }
    size_t length = (size_t)added;
    bool first = true;
    for (uint32_t bin = 0; bin < ROUNDIE_DISPATCH_BINS; bin++) {
        uint32_t count = snapshot->bins[kind][bin];
        if (count == 0) {
            continue;
        }
        added = snprintf(out + length, capacity - length, "%s[%" PRIu32 ",%" PRIu32 "]", first ? "" : ",", bin, count);
        if (added < 0 || (size_t)added >= capacity - length) {
            return 0;
        }
        length += (size_t)added;
        first = false;
    }
    added = snprintf(out + length, capacity - length, "]]");
    if (added < 0 || (size_t)added >= capacity - length) {
        return 0;
    }
    return length + (size_t)added;
}

static void dispatch_reply(const char *id, esp_err_t error)
{
    roundie_dispatch_snapshot_t *snapshot = heap_caps_malloc(sizeof(*snapshot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *response = heap_caps_malloc(DISPATCH_RESPONSE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (snapshot == NULL || response == NULL) {
        error = ESP_ERR_NO_MEM;
    } else if (error == ESP_OK && !roundie_elf_dispatch_snapshot(snapshot)) {
        error = ESP_ERR_INVALID_STATE;
    }
    size_t length = 0;
    if (response != NULL) {
        int added = 0;
        if (error != ESP_OK) {
            added = snprintf(response, DISPATCH_RESPONSE, "\n!RE1 %s %d {}\n", id, (int)error);
            length = added > 0 && (size_t)added < DISPATCH_RESPONSE ? (size_t)added : 0;
        } else {
            added = snprintf(response, DISPATCH_RESPONSE, "\n!RE1 %s 0 {\"instance\":%" PRIu32 ",\"first_us\":%" PRIu32
                             ",\"callback\":", id, snapshot->instance, snapshot->first_callback_us);
            length = added > 0 && (size_t)added < DISPATCH_RESPONSE ? (size_t)added : 0;
            size_t part = length > 0 ? dispatch_kind(response + length, DISPATCH_RESPONSE - length, snapshot,
                                                     ROUNDIE_DISPATCH_CALLBACK) : 0;
            length = part > 0 ? length + part : 0;
            if (length > 0) {
                added = snprintf(response + length, DISPATCH_RESPONSE - length, ",\"latency\":");
                length = added > 0 && (size_t)added < DISPATCH_RESPONSE - length ? length + (size_t)added : 0;
            }
            part = length > 0 ? dispatch_kind(response + length, DISPATCH_RESPONSE - length, snapshot,
                                              ROUNDIE_DISPATCH_LATENCY) : 0;
            length = part > 0 ? length + part : 0;
            if (length > 0) {
                added = snprintf(response + length, DISPATCH_RESPONSE - length, "}\n");
                length = added > 0 && (size_t)added < DISPATCH_RESPONSE - length ? length + (size_t)added : 0;
            }
        }
        /* The reply is larger than the driver's buffer: write it in pieces,
         * giving up when the host stops reading. */
        size_t sent = 0;
        while (sent < length) {
            int written = usb_serial_jtag_write_bytes(response + sent, length - sent, pdMS_TO_TICKS(100));
            if (written <= 0) {
                break;
            }
            sent += (size_t)written;
        }
    }
    heap_caps_free(response);
    heap_caps_free(snapshot);
}
#endif

/* APPDATA <package id> <name>: the contents of an ABI 4 application's private
 * file (docs/device-services.md section 12.12), at most APPDATA_MAX bytes, in
 * hex. Hardware tests read the report a diagnostic application wrote through
 * the public storage service, so their key assertions do not depend on log
 * lines that a full buffer can drop. Development builds only; read-only;
 * the names follow the storage service's rules, so no path leaves the
 * application's directory. Runs on io_worker, as the storage service does. */
#define APPDATA_MAX 640U

static bool appdata_name_valid(const char *name, size_t length, size_t limit)
{
    if (length == 0 || length >= limit || name[0] == '.') {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        char ch = name[i];
        bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '.' || ch == '_' || ch == '-';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

#define APPDATA_RESPONSE (64U + 2U * APPDATA_MAX)

static void appdata_reply(const char *id, esp_err_t error, const char *argument)
{
    /* PSRAM for the command's lifetime: a static buffer cost about 2 KiB of
     * internal RAM in every development build (measured, 0.3.111). */
    uint8_t *contents = heap_caps_malloc(APPDATA_MAX + APPDATA_RESPONSE, MALLOC_CAP_SPIRAM);
    if (contents == NULL) {
        char refused[64];
        int length = snprintf(refused, sizeof(refused), "\n!RE1 %s %d {}\n", id, (int)ESP_ERR_NO_MEM);
        if (length > 0 && (size_t)length < sizeof(refused)) {
            usb_serial_jtag_write_bytes(refused, (size_t)length, pdMS_TO_TICKS(100));
        }
        return;
    }
    char *response = (char *)contents + APPDATA_MAX;
    size_t size = 0;
    bool truncated = false;
    const char *space = argument != NULL ? strchr(argument, ' ') : NULL;
    if (error == ESP_OK && space == NULL) {
        error = ESP_ERR_INVALID_ARG;
    }
    if (error == ESP_OK) {
        size_t id_length = (size_t)(space - argument);
        const char *name = space + 1;
        if (!appdata_name_valid(argument, id_length, ROUNDIE_PACKAGE_ID) ||
            !appdata_name_valid(name, strlen(name), REP_STORAGE_NAME_MAX)) {
            error = ESP_ERR_INVALID_ARG;
        } else {
            char path[sizeof(ROUNDIE_APP_DATA_DIRECTORY) + ROUNDIE_PACKAGE_ID + REP_STORAGE_NAME_MAX + 2];
            int written = snprintf(path, sizeof(path), "%s/%.*s/%s", ROUNDIE_APP_DATA_DIRECTORY, (int)id_length,
                                   argument, name);
            int file = -1;
            if (written > 0 && (size_t)written < sizeof(path)) {
                file = roundie_io_open(path, O_RDONLY, 0);
            }
            if (file < 0) {
                error = ESP_ERR_NOT_FOUND;
            } else {
                ssize_t got = roundie_io_read(file, contents, APPDATA_MAX);
                uint8_t extra = 0;
                if (got < 0) {
                    error = ESP_FAIL;
                } else {
                    size = (size_t)got;
                    truncated = size == APPDATA_MAX && roundie_io_read(file, &extra, 1) == 1;
                }
                roundie_io_close(file);
            }
        }
    }
    int length = snprintf(response, APPDATA_RESPONSE, "\n!RE1 %s %d {\"size\":%u,\"truncated\":%u,\"hex\":\"",
                          id, (int)error, (unsigned)size, truncated ? 1U : 0U);
    if (length <= 0 || (size_t)length + 2U * size + 3U > APPDATA_RESPONSE) {
        heap_caps_free(contents);
        return;
    }
    static const char digits[] = "0123456789abcdef";
    size_t used = (size_t)length;
    for (size_t i = 0; i < size; i++) {
        response[used] = digits[contents[i] >> 4];
        response[used + 1] = digits[contents[i] & 0x0F];
        used += 2;
    }
    memcpy(response + used, "\"}\n", 3);
    used += 3;
    usb_serial_jtag_write_bytes(response, used, pdMS_TO_TICKS(200));
    heap_caps_free(contents);
}

void roundie_elf_command(char *line, bool discard)
{
    roundie_elf_poll(esp_timer_get_time());
    roundie_ota_command_t command;
    /* Save only the bounded runtime operation before the shared transfer parser
     * tokenizes it. A second STATUS parse validates its exact frame/ID. */
    char runtime[128] = {0}; /* APPDATA: 8 + package id + 1 + name */
    size_t length_in = strlen(line);
    bool start = length_in >= 20 && strncmp(line + 14, "START ", 6) == 0;
    if (length_in >= 14 && length_in - 14 < sizeof(runtime)) {
        memcpy(runtime, line + 14, length_in - 14 + 1);
    }
    if (strncmp(runtime, "UI ", 3) == 0) {
        char frame[21];
        memcpy(frame, line, 14);
        memcpy(frame + 14, "STATUS", 7);
        esp_err_t ui_error = roundie_transfer_parse(frame, discard, "!RE1 ", "RUN", &command);
        if (ui_error == ESP_OK) {
            ui_error = ui_command(runtime);
        }
        ui_reply(command.id, ui_error);
        return;
    }
    if (strncmp(runtime, "APPDATA ", 8) == 0) {
        char frame[21];
        memcpy(frame, line, 14);
        memcpy(frame + 14, "STATUS", 7);
        esp_err_t appdata_error = roundie_transfer_parse(frame, discard, "!RE1 ", "RUN", &command);
        appdata_reply(command.id, appdata_error, appdata_error == ESP_OK ? runtime + 8 : NULL);
        return;
    }
#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
    if (strcmp(runtime, "DISPATCH") == 0) {
        char frame[21];
        memcpy(frame, line, 14);
        memcpy(frame + 14, "STATUS", 7);
        esp_err_t dispatch_error = roundie_transfer_parse(frame, discard, "!RE1 ", "RUN", &command);
        dispatch_reply(command.id, dispatch_error);
        return;
    }
#endif
    if (strcmp(runtime, "BUDGET") == 0) {
        char frame[21];
        memcpy(frame, line, 14);
        memcpy(frame + 14, "STATUS", 7);
        esp_err_t budget_error = roundie_transfer_parse(frame, discard, "!RE1 ", "RUN", &command);
        budget_reply(command.id, budget_error);
        return;
    }
    esp_err_t error = roundie_transfer_parse(line, discard, "!RE1 ", start ? "START" : "RUN", &command);
    if (error == ESP_OK) {
        error = operate(&command, start);
    } else if (runtime[0] != '\0' && length_in >= 14) {
        char frame[21];
        memcpy(frame, line, 14);
        memcpy(frame + 14, "STATUS", 7);
        if (roundie_transfer_parse(frame, discard, "!RE1 ", "RUN", &command) == ESP_OK) {
            error = runtime_command(runtime);
        }
    }
    roundie_elf_status_t current;
    roundie_elf_status(&current);
    char safe_error[ROUNDIE_ELF_ERROR_SIZE];
    const char *source = last_error[0] != '\0' ? last_error : current.error;
    for (size_t i = 0; i < sizeof(safe_error); i++) {
        char ch = source[i];
        safe_error[i] = ch == '\0' || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '.' || ch == ':' || ch == '_' || ch == '-' ? ch : '_';
        if (ch == '\0') {
            break;
        }
    }
    safe_error[sizeof(safe_error) - 1] = '\0';
    /* Five fixed-width counters per snapshot: internal free/largest, PSRAM
     * free, executable free/largest. Compact arrays keep one bounded reply. */
#define MF "[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "]"
#define MV(m) (m).internal_free, (m).internal_largest, (m).psram_free, (m).exec_free, (m).exec_largest
    char response[2048];
    int length = snprintf(response, sizeof(response),
        "\n!RE1 %s %d {\"allowed\":%u,\"busy\":%u,\"session\":\"%08" PRIx32 "\",\"received\":%zu,\"total\":%zu,"
        "\"state\":%u,\"instance\":%" PRIu32 ",\"completed\":%" PRIu32 ",\"abi\":%" PRIu32 ",\"loader\":\"1.3.5\","
        "\"code\":%" PRIu32 ",\"data\":%" PRIu32 ",\"alloc\":%" PRIu32 ",\"alloc_peak\":%" PRIu32 ",\"calls\":%" PRIu32 ","
        "\"load_us\":%" PRIu32 ",\"execute_us\":%" PRIu32 ",\"unload_us\":%" PRIu32 ","
        "\"loader_result\":%d,\"app_result\":%" PRId32 ",\"executed\":%u,\"over_budget\":%u,\"error\":\"%s\","
        "\"before\":" MF ",\"relocated\":" MF ",\"during\":" MF ",\"after\":" MF ","
        "\"callbacks\":%" PRIu32 ",\"callback_max_us\":%" PRIu32 ",\"init_us\":%" PRIu32 ","
        "\"suspend_us\":%" PRIu32 ",\"resume_us\":%" PRIu32 ",\"shutdown_us\":%" PRIu32 ","
        "\"events\":%" PRIu32 ",\"ticks\":%" PRIu32 ",\"users\":%" PRIu32 ",\"ui_events\":%" PRIu32 ",\"value\":%" PRIu32 ","
        "\"latency_max_us\":%" PRIu32 ",\"queue\":%" PRIu32 ",\"dropped\":%" PRIu32 ","
        "\"coalesced\":%" PRIu32 ",\"rejected\":%" PRIu32 ","
        "\"resources\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "],"
        "\"timer\":%" PRIu32 ",\"subscriptions\":%" PRIu32 ","
        "\"ack\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "],"
        "\"detached\":[%" PRIu32 ",%" PRIu32 "],"
        "\"control\":[%" PRIu32 ",%" PRIu32 ",%" PRId32 "]}\n",
        command.id, (int)error, permitted, roundie_app_runtime_busy(), session, received, total,
        (unsigned)current.state, current.instance, current.completed, current.abi_version, current.code_bytes, current.data_bytes,
        current.alloc_bytes, current.alloc_peak, current.api_calls, current.load_us, current.execute_us,
        current.unload_us, current.loader_result, current.app_result, current.executed, current.over_budget,
        safe_error, MV(current.before), MV(current.relocated), MV(current.during), MV(current.after),
        current.callbacks, current.callback_max_us, current.init_us, current.suspend_us, current.resume_us,
        current.shutdown_us, current.events_delivered, current.timers_delivered, current.users_delivered,
        current.ui_delivered, current.last_value, current.latency_max_us, current.queue_depth, current.events_dropped,
        current.events_coalesced, current.events_rejected, current.resources_acquired,
        current.resources_released, current.resources_reclaimed, current.resources_outstanding,
        current.timer_handle, current.subscriptions,
        current.holds, current.unload_blocked, current.ack_wait_us, current.ack_wait_max_us,
        current.detached_submitted, roundie_elf_storage4_pending(),
        current.control_submitted,
        current.control_completed, current.control_result);
    if (length > 0 && (size_t)length < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
    }
}
#endif
