/*
 * Diagnostic: the deadline and time services (docs/rep4-diag.md). Refusals,
 * arm, read, cancel and the per-package limit; it leaves the key "fire"
 * armed for FIRE_MS, which the system must show after the application has
 * ended. Report "deadline.txt", then "DIAG deadline report written".
 */
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_deadline.h"
#include "rep/rep4_storage.h"
#include "rep/rep4_time.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_TIME, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_DEADLINE, 1, 1, REP_DEADLINE_F_ABSOLUTE, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define FIRE_MS 20000U
#define REPORT_BYTES 500U
#define FAILED_NAMES 200U

static const rep_core_v1_t *core;
static const rep_storage_service_v1_t *storage;
static const rep_deadline_service_v1_t *deadline;
static const rep_time_service_v1_t *clock_service;
static uint32_t instance;
static struct {
    uint32_t pass, fail, failed_length;
    char failed[FAILED_NAMES];
    rep_handle_t report_write;
} diag;
static char report[REPORT_BYTES];
static uint32_t report_length;

static void text(char *out, uint32_t capacity, uint32_t *length, const char *value)
{
    while (*value != '\0' && *length + 1U < capacity) {
        out[*length] = *value;
        (*length)++;
        value++;
    }
}

static void number(char *out, uint32_t capacity, uint32_t *length, int64_t value)
{
    char digits[20];
    uint32_t count = 0;
    uint64_t magnitude = value < 0 ? (uint64_t)(-(value + 1)) + 1U : (uint64_t)value;
    if (value < 0) {
        text(out, capacity, length, "-");
    }
    do {
        digits[count] = (char)('0' + (int)(magnitude % 10U));
        count++;
        magnitude /= 10U;
    } while (magnitude != 0 && count < sizeof(digits));
    while (count > 0 && *length + 1U < capacity) {
        count--;
        out[*length] = digits[count];
        (*length)++;
    }
}

static void field(const char *name, int64_t value)
{
    text(report, sizeof(report), &report_length, name);
    text(report, sizeof(report), &report_length, "=");
    number(report, sizeof(report), &report_length, value);
    text(report, sizeof(report), &report_length, "\n");
}

static void check(const char *name, int condition)
{
    if (condition) {
        diag.pass++;
        return;
    }
    diag.fail++;
    if (diag.failed_length != 0) {
        text(diag.failed, sizeof(diag.failed), &diag.failed_length, ",");
    }
    text(diag.failed, sizeof(diag.failed), &diag.failed_length, name);
}

static void log_line(const char *line)
{
    uint32_t length = 0;
    while (line[length] != '\0') {
        length++;
    }
    (void)core->log(instance, REP_LOG_INFO, line, length);
}

/* arm_at needs the wall time; `utc` is it, or negative. */
static void alarm_checks(int64_t utc)
{
    static const char key[] = "alarm";
    rep_deadline_state_t state;
    state.struct_size = sizeof(state);
    if (utc < 0) {
        check("alarm-no-time", deadline->arm_at(instance, key, 5, 4000000000) == REP_ERR_UNAVAILABLE);
        return;
    }
    check("alarm-past", deadline->arm_at(instance, key, 5, utc) == REP_ERR_INVALID);
    check("alarm-far", deadline->arm_at(instance, key, 5, utc + 8 * 86400) == REP_ERR_INVALID);
    check("alarm", deadline->arm_at(instance, key, 5, utc + 3600) == REP_OK);
    check("alarm-armed", deadline->read(instance, key, 5, &state) == REP_OK && state.state == REP_DEADLINE_ARMED &&
                             state.flags == REP_DEADLINE_STATE_ABSOLUTE && state.remaining_ms > 3590000U);
    check("alarm-cancel", deadline->cancel(instance, key, 5) == REP_OK);
}

static void checks(void)
{
    static const char key[] = "fire";
    static const char long_key[] = "0123456789abcdefg";
    static const char extra[4][2] = {{'a', 0}, {'b', 0}, {'c', 0}, {'d', 0}};
    rep_deadline_state_t state;
    state.struct_size = sizeof(state);
    check("key-empty", deadline->arm(instance, key, 0, 5000) == REP_ERR_INVALID);
    check("key-long", deadline->arm(instance, long_key, 17, 5000) == REP_ERR_INVALID);
    check("delay-short", deadline->arm(instance, key, 4, 999) == REP_ERR_INVALID);
    check("delay-long", deadline->arm(instance, key, 4, REP_DEADLINE_DELAY_MAX_MS + 1U) == REP_ERR_INVALID);
    check("none", deadline->read(instance, key, 4, &state) == REP_OK && state.state == REP_DEADLINE_NONE);
    check("cancel-none", deadline->cancel(instance, key, 4) == REP_ERR_STALE);
    check("arm", deadline->arm(instance, key, 4, 60000) == REP_OK);
    check("armed", deadline->read(instance, key, 4, &state) == REP_OK && state.state == REP_DEADLINE_ARMED &&
                       state.remaining_ms > 59000U && state.remaining_ms <= 60000U);
    check("cancel", deadline->cancel(instance, key, 4) == REP_OK);
    check("cancelled", deadline->read(instance, key, 4, &state) == REP_OK && state.state == REP_DEADLINE_NONE);
    check("arm-again", deadline->arm(instance, key, 4, FIRE_MS) == REP_OK);
    for (uint32_t i = 0; i < 3U; i++) {
        check("arm-more", deadline->arm(instance, extra[i], 1, 600000) == REP_OK);
    }
    check("limit", deadline->arm(instance, extra[3], 1, 600000) == REP_ERR_LIMIT);
    for (uint32_t i = 0; i < 3U; i++) {
        check("cancel-more", deadline->cancel(instance, extra[i], 1) == REP_OK);
    }
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    const void *table = NULL;
    if (core->service_get(instance, REP_SVC_STORAGE, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    storage = table;
    if (core->service_get(instance, REP_SVC_DEADLINE, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    deadline = table;
    if (core->service_get(instance, REP_SVC_TIME, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    clock_service = table;
    checks();
    rep_time_t now;
    now.struct_size = sizeof(now);
    int32_t timed = clock_service->now(instance, &now);
    check("time", timed == REP_OK || timed == REP_ERR_UNAVAILABLE);
    alarm_checks(timed == REP_OK ? (int64_t)now.days * 86400 + now.ms_of_day / 1000U - now.utc_offset_s : -1);
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("time_result", timed);
    field("days", timed == REP_OK ? now.days : 0U);
    field("ms_of_day", timed == REP_OK ? now.ms_of_day : 0U);
    field("utc_offset_s", timed == REP_OK ? now.utc_offset_s : 0);
    field("done", 1);
    if (storage->write(instance, "deadline.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG deadline report-write FAIL");
    }
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    instance = context->instance;
    if (event->kind == REP_EVENT_COMPLETED && event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG deadline report written" : "DIAG deadline report-write FAIL");
    }
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    .abi = REP4_ABI,
    .struct_size = sizeof(descriptor),
    .start = start,
    .on_event = on_event,
};

const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    core = table;
    return &descriptor;
}
