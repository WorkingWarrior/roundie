/* ABI 4 power service diagnostic application (EXPERIMENTAL; ABI 4 is not
 * frozen; docs/rep4-diag.md, docs/device-services.md section 12.10).
 *
 * Built only from the public SDK: one ELF for every board. What the board can
 * report is learnt from service_info at run time, never from a board name.
 *
 * on_start: discovery, argument checks, battery(), the cost of battery(), the
 * subscription limit, one subscription. Events are checked against battery()
 * and the feature bits as they arrive. After REPORT_AFTER_US (more than two
 * sampling periods) the result is written to the private file "power.txt"
 * through the storage service; the host reads it with RE1 APPDATA, so the key
 * results do not depend on log lines. One log line marks the end.
 *
 * power.txt, one "key=value" per line:
 *   instance, pass, fail, failed (the first failed checks), state, features,
 *   flags, percent, voltage_mv, current_ma, temperature_deci_c, revision,
 *   sampled_us, events, coalesced, first_event_us, battery_ns, sub_limit,
 *   done=1 (last line). */
#include "rep/rep4.h"
#include "rep/rep4_power.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_POWER, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define REPORT_AFTER_US 12000000U
#define BATTERY_CALLS 200U
#define FAILED_NAMES 160U
#define REPORT_BYTES 600U

static const rep_core_v1_t *core;
static const rep_power_service_v1_t *power;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t state;
    uint32_t features;
    rep_power_battery_t battery;
    int32_t battery_status;
    uint32_t events;
    uint32_t coalesced;
    uint64_t subscribed_us;
    uint64_t first_event_us; /* subscribe to the first event; 0 = none */
    uint32_t battery_ns;     /* mean cost of one battery() call */
    uint32_t sub_limit;
    rep_handle_t subscription;
    rep_handle_t report_timer;
    rep_handle_t report_write;
} diag;

static char report[REPORT_BYTES];
static uint32_t report_length;

/* ---- text ------------------------------------------------------------- */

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

static void log_line(const char *value)
{
    char line[REP_LOG_MAX_BYTES];
    uint32_t length = 0;
    text(line, sizeof(line), &length, value);
    (void)core->log(instance, REP_LOG_INFO, line, length);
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

static uint64_t now_us(void)
{
    uint64_t now = 0;
    (void)core->monotonic_us(instance, &now);
    return now;
}

/* ---- checks ----------------------------------------------------------- */

/* Every valid reading needs its feature; values stay in their ranges. */
static int consistent(uint32_t flags, uint16_t percent)
{
    const uint32_t f = diag.features;
    int ok = 1;
    ok = ok && ((flags & REP_POWER_PERCENT_VALID) == 0 || ((f & REP_POWER_F_PERCENT) != 0 && percent <= 100));
    ok = ok && ((flags & REP_POWER_VOLTAGE_VALID) == 0 || (f & REP_POWER_F_VOLTAGE) != 0);
    ok = ok && ((flags & REP_POWER_CURRENT_VALID) == 0 || (f & REP_POWER_F_CURRENT) != 0);
    ok = ok && ((flags & REP_POWER_TEMPERATURE_VALID) == 0 || (f & REP_POWER_F_TEMPERATURE) != 0);
    ok = ok && ((flags & REP_POWER_FULL) == 0 || (f & REP_POWER_F_FULL) != 0);
    /* Without a sense line, external power is reported only while charging. */
    ok = ok && ((f & REP_POWER_F_SOURCE) != 0 || (flags & REP_POWER_EXTERNAL_POWER) == 0 ||
                (flags & REP_POWER_CHARGING) != 0);
    ok = ok && ((flags & REP_POWER_CRITICAL) == 0 || (flags & REP_POWER_LOW) != 0);
    ok = ok && ((flags & (REP_POWER_LOW | REP_POWER_CRITICAL)) == 0 || (flags & REP_POWER_PERCENT_VALID) != 0);
    ok = ok && ((flags & REP_POWER_PRESENT) != 0 ||
                (flags & (REP_POWER_PERCENT_VALID | REP_POWER_VOLTAGE_VALID | REP_POWER_CHARGING)) == 0);
    return ok;
}

static int32_t read_battery(void)
{
    diag.battery.struct_size = sizeof(diag.battery);
    diag.battery_status = power->battery(instance, &diag.battery);
    return diag.battery_status;
}

static void start_checks(void)
{
    rep_power_battery_t small;
    small.struct_size = 16;
    check("battery-null", power->battery(instance, (rep_power_battery_t *)0) == REP_ERR_INVALID);
    check("battery-small", power->battery(instance, &small) == REP_ERR_INVALID);
    rep_handle_t refused = 7;
    check("subscribe-topic", power->subscribe(instance, 99, 0, &refused) == REP_ERR_INVALID && refused == 0);
    check("subscribe-flags",
          power->subscribe(instance, REP_POWER_TOPIC_BATTERY, 1, &refused) == REP_ERR_INVALID && refused == 0);

    int32_t status = read_battery();
    check("battery-read", status == REP_OK || status == REP_ERR_UNAVAILABLE);
    check("battery-size", diag.battery.struct_size == sizeof(diag.battery));
    check("battery-consistent", consistent(diag.battery.flags, diag.battery.percent));
    check("battery-revision", status != REP_OK || diag.battery.revision != 0);
    uint64_t now = now_us();
    check("battery-sampled-past", status != REP_OK || diag.battery.sampled_us <= now);

    /* The cost of a call; nothing reaches the hardware. */
    uint64_t begin = now_us();
    for (uint32_t i = 0; i < BATTERY_CALLS; i++) {
        (void)read_battery();
    }
    diag.battery_ns = (uint32_t)((now_us() - begin) * 1000U / BATTERY_CALLS);

    /* Discover the subscription limit, then keep one. */
    rep_handle_t handles[32];
    uint32_t opened = 0;
    while (opened < 32U && power->subscribe(instance, REP_POWER_TOPIC_BATTERY, 0, &handles[opened]) == REP_OK) {
        opened++;
    }
    diag.sub_limit = opened;
    check("subscribe-limit", opened >= 1U && opened < 32U);
    for (uint32_t i = 0; i < opened; i++) {
        check("subscribe-close", core->handle_close(instance, handles[i]) == REP_OK);
    }
    diag.subscribed_us = now_us();
    check("subscribe", power->subscribe(instance, REP_POWER_TOPIC_BATTERY, 0, &diag.subscription) == REP_OK &&
                           diag.subscription != 0);
}

static void battery_event(const rep_event_v4_t *event)
{
    rep_power_battery_event_t payload;
    const uint8_t *from = event->data;
    uint8_t *to = (uint8_t *)&payload;
    for (uint32_t i = 0; i < sizeof(payload); i++) {
        to[i] = from[i];
    }
    uint64_t now = now_us();
    if (diag.events == 0) {
        diag.first_event_us = now - diag.subscribed_us;
    }
    /* The event's time is when it was posted, not the (older) sample time. */
    check("event-time", event->monotonic_us <= now && now - event->monotonic_us < 1000000U);
    diag.events++;
    if ((event->flags & REP_EVENT_F_COALESCED) != 0) {
        diag.coalesced++;
    }
    check("event-handle", event->handle == diag.subscription);
    check("event-length", event->payload_length == sizeof(payload));
    check("event-consistent", consistent(payload.flags, payload.percent));
    /* battery() never goes back behind an event it already posted. */
    int32_t status = read_battery();
    check("event-battery", status == REP_OK && diag.battery.revision >= event->revision);
    if (status == REP_OK && diag.battery.revision == event->revision) {
        check("event-matches", diag.battery.flags == payload.flags && diag.battery.percent == payload.percent);
    }
}

static void write_report(void)
{
    (void)read_battery();
    report_length = 0;
    field("instance", instance);
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("state", diag.state);
    field("features", diag.features);
    field("status", diag.battery_status);
    field("flags", diag.battery.flags);
    field("percent", diag.battery.percent);
    field("voltage_mv", diag.battery.voltage_mv);
    field("current_ma", diag.battery.current_ma);
    field("temperature_deci_c", diag.battery.temperature_deci_c);
    field("revision", diag.battery.revision);
    field("sampled_us", (int64_t)diag.battery.sampled_us);
    field("now_us", (int64_t)now_us());
    field("events", diag.events);
    field("coalesced", diag.coalesced);
    field("first_event_us", (int64_t)diag.first_event_us);
    field("battery_ns", diag.battery_ns);
    field("sub_limit", diag.sub_limit);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "power.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG power report-write FAIL");
    }
}

/* ---- callbacks -------------------------------------------------------- */

static int32_t init(const rep_context_v4_t *context)
{
    instance = context->instance;
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    const void *table = (const void *)0;
    if (core->service_get(instance, REP_SVC_STORAGE, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    storage = table;
    rep_service_info_t info;
    info.struct_size = sizeof(info);
    check("power-info", core->service_info(instance, REP_SVC_POWER, &info) == REP_OK);
    diag.state = info.state;
    diag.features = info.features[0];
    if (info.state == REP_SVC_PRESENT) {
        table = (const void *)0;
        check("power-get", core->service_get(instance, REP_SVC_POWER, 1, 0, &table) == REP_OK);
        power = table;
        check("power-table", power != (const void *)0 && power->header.service == REP_SVC_POWER &&
                                 power->header.struct_size >= sizeof(*power));
        check("power-features", (diag.features & REP_POWER_F_BATTERY) != 0);
        if (power != (const void *)0) {
            start_checks();
        }
    } else {
        /* A board without a battery reading: no table, and that is no fault. */
        check("power-absent", core->service_get(instance, REP_SVC_POWER, 1, 0, &table) != REP_OK);
    }
    if (core->timer_start(instance, REPORT_AFTER_US, REP_TIMER_F_ONE_SHOT, &diag.report_timer) != REP_OK) {
        return REP_ERR_LIMIT;
    }
    log_line("DIAG power started");
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_POWER && event->kind == REP_POWER_EVENT_BATTERY) {
        battery_event(event);
    } else if (event->service == REP_SVC_CORE && event->handle == diag.report_timer) {
        if (diag.state == REP_SVC_PRESENT) {
            check("events-received", diag.events >= 1U);
        }
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG power report written" : "DIAG power report-write FAIL");
    }
    return REP_OK;
}

static int32_t lifecycle(const rep_context_v4_t *context)
{
    (void)context;
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    REP4_ABI, sizeof(rep_descriptor_v4_t), init, start, on_event, lifecycle, lifecycle, lifecycle, lifecycle,
};

__attribute__((visibility("default")))
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    if (table == (const rep_core_v1_t *)0 || table->header.service != REP_SVC_CORE || table->header.major != 1 ||
        table->header.struct_size < sizeof(rep_table_header_t)) {
        return (const rep_descriptor_v4_t *)0;
    }
    core = table;
    return &descriptor;
}
