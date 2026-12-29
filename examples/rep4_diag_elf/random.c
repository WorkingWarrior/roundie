/*
 * Diagnostic: the random service (docs/rep4-diag.md). Refusals, fill() and
 * DRAWS dice throws; the counts go to "random.txt" and "DIAG random report
 * written" follows.
 */
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_random.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_RANDOM, 1, 0, 0, 0));

#define DRAWS 6000U
#define REPORT_BYTES 500U
#define FAILED_NAMES 200U

static const rep_core_v1_t *core;
static const rep_storage_service_v1_t *storage;
static const rep_random_service_v1_t *random_service;
static uint32_t instance;
static struct {
    uint32_t pass, fail, failed_length;
    char failed[FAILED_NAMES];
    rep_handle_t report_write;
} diag;
static char report[REPORT_BYTES];
static uint32_t report_length;
static uint8_t bytes[256];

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

static void checks(void)
{
    int32_t value = 99;
    check("fill-zero", random_service->fill(instance, bytes, 0) == REP_ERR_INVALID);
    check("fill-long", random_service->fill(instance, bytes, REP_RANDOM_MAX + 1U) == REP_ERR_INVALID);
    check("fill-null", random_service->fill(instance, (void *)0, 4) == REP_ERR_INVALID);
    check("uniform-order", random_service->uniform(instance, 2, 1, &value) == REP_ERR_INVALID && value == 99);
    check("uniform-null", random_service->uniform(instance, 1, 2, (int32_t *)0) == REP_ERR_INVALID);
    check("uniform-one", random_service->uniform(instance, -5, -5, &value) == REP_OK && value == -5);
    check("fill", random_service->fill(instance, bytes, sizeof(bytes)) == REP_OK);
    uint32_t differing = 0;
    for (uint32_t i = 1; i < sizeof(bytes); i++) {
        differing += bytes[i] != bytes[0] ? 1U : 0U;
    }
    check("fill-varies", differing > 200U);
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    const void *table = NULL;
    if (core->service_get(instance, REP_SVC_STORAGE, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    storage = table;
    if (core->service_get(instance, REP_SVC_RANDOM, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    random_service = table;
    checks();
    uint32_t counts[6] = {0};
    uint32_t outside = 0;
    for (uint32_t i = 0; i < DRAWS; i++) {
        int32_t value = 0;
        if (random_service->uniform(instance, 1, 6, &value) != REP_OK || value < 1 || value > 6) {
            outside++;
        } else {
            counts[value - 1]++;
        }
    }
    check("outside", outside == 0U);
    for (uint32_t i = 0; i < 6U; i++) {
        /* 1000 expected, standard deviation 29: a sanity bound, not an entropy test. */
        check("spread", counts[i] > 850U && counts[i] < 1150U);
    }
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    for (uint32_t i = 0; i < 6U; i++) {
        text(report, sizeof(report), &report_length, "count");
        number(report, sizeof(report), &report_length, i + 1U);
        field("", counts[i]);
    }
    field("done", 1);
    if (storage->write(instance, "random.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG random report-write FAIL");
    }
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    instance = context->instance;
    if (event->kind == REP_EVENT_COMPLETED && event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG random report written" : "DIAG random report-write FAIL");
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
