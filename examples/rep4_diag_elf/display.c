/* ABI 4 display service and power leases diagnostic application
 * (EXPERIMENTAL; ABI 4 is not frozen; docs/rep4-diag.md,
 * docs/device-services.md sections 11 and 12.3).
 *
 * Built only from the public SDK: one ELF for every board. Geometry, features
 * and limits are learnt at run time, never from a board name.
 *
 * on_start: discovery, geometry, argument checks, the cost of state(), one
 * subscription; after QUIET_US without work (E5b.2: nothing else wakes the
 * GUI then) a brightness lease (LEASE_PERCENT) and a keep-on lease. The
 * phases then follow the display events:
 *   APPLY    the state shows both leases (KEPT_ON, LEASED_BRIGHTNESS and the
 *            leased level): the GUI applied them, within APPLIED_MAX_US of the
 *            grant (the grant itself wakes the GUI); renew, then close the
 *            brightness lease.
 *   RELEASE  the state shows the user's level again without the flag.
 *   OFF      the host turns the screen off as the user would (RW1 SCREEN OFF):
 *            the keep-on lease ends (UNAVAILABLE, reason USER), the state is
 *            OFF, and keep-on is refused (DENIED) for this instance.
 *   ON       the host turns it on again: the state is ON. The report follows.
 * The result goes to the private file "display.txt" through the storage
 * service; the host reads it with RE1 APPDATA, so no log line decides it. A
 * one-shot timer writes the report anyway after TIMEOUT_US.
 *
 * display.txt, one "key=value" per line: instance, pass, fail, failed, phase,
 * display_features, power_features, width, height, shape, radius, inset,
 * formats, info_flags, events, coalesced, user_brightness, applied_us,
 * released_us, off_us, keep_end_status, keep_end_reason, denied_status,
 * state_ns, renew_ns, done=1 (last line). */
#include "rep/rep4.h"
#include "rep/rep4_display.h"
#include "rep/rep4_power.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_DISPLAY, 1, 0),
              REP4_USE(REP_SVC_POWER, 1, 1),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 40000000U
#define QUIET_US 2000000U
#define APPLIED_MAX_US 250000U
#define LEASE_PERCENT 30U
#define STATE_CALLS 200U
#define FAILED_NAMES 160U
#define REPORT_BYTES 700U

enum {
    PHASE_START = 0,
    PHASE_APPLY,   /* waiting for both leases in the state */
    PHASE_RELEASE, /* brightness closed: waiting for the user's level */
    PHASE_OFF,     /* waiting for the user's screen-off */
    PHASE_ON,      /* off seen: waiting for the screen to come back */
    PHASE_DONE,
};

static const rep_core_v1_t *core;
static const rep_display_service_v1_t *display;
static const rep_power_service_v1_t *power; /* minor 1, or none */
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t phase;
    uint32_t display_features;
    uint32_t power_features;
    rep_display_info_t info;
    rep_display_state_t state;
    uint32_t events;
    uint32_t coalesced;
    uint32_t user_brightness; /* the level before and after the lease */
    uint64_t acquired_us;
    uint64_t released_at_us;
    uint64_t applied_us;  /* acquisition to the event that shows it */
    uint64_t released_us; /* close to the event without it */
    uint64_t off_us;      /* first OFF event to the keep-on end, signed by order */
    uint64_t off_seen_us;
    int32_t keep_end_status;
    uint32_t keep_end_reason;
    int32_t denied_status;
    uint32_t state_ns;
    uint32_t renew_ns;
    rep_handle_t subscription;
    rep_handle_t keep;
    rep_handle_t bright;
    rep_handle_t timeout;
    rep_handle_t quiet;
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

static void copy(void *to, const void *from, uint32_t length)
{
    uint8_t *out = to;
    const uint8_t *in = from;
    for (uint32_t i = 0; i < length; i++) {
        out[i] = in[i];
    }
}

/* ---- report ----------------------------------------------------------- */

static void write_report(void)
{
    if (diag.report_write != 0) {
        return;
    }
    report_length = 0;
    field("instance", instance);
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("phase", diag.phase);
    field("display_features", diag.display_features);
    field("power_features", diag.power_features);
    field("width", diag.info.width);
    field("height", diag.info.height);
    field("shape", diag.info.shape);
    field("radius", diag.info.visible_radius);
    field("inset", diag.info.safe_inset);
    field("formats", diag.info.formats);
    field("info_flags", diag.info.flags);
    field("events", diag.events);
    field("coalesced", diag.coalesced);
    field("user_brightness", diag.user_brightness);
    field("applied_us", (int64_t)diag.applied_us);
    field("released_us", (int64_t)diag.released_us);
    field("off_us", (int64_t)diag.off_us);
    field("keep_end_status", diag.keep_end_status);
    field("keep_end_reason", diag.keep_end_reason);
    field("denied_status", diag.denied_status);
    field("state_ns", diag.state_ns);
    field("renew_ns", diag.renew_ns);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "display.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG display report-write FAIL");
    }
}

/* ---- checks ----------------------------------------------------------- */

static int32_t read_state(void)
{
    diag.state.struct_size = sizeof(diag.state);
    return display->state(instance, &diag.state);
}

static void geometry_checks(void)
{
    rep_display_info_t *info = &diag.info;
    info->struct_size = sizeof(*info);
    check("describe", display->describe(instance, info) == REP_OK);
    check("describe-size", info->struct_size == sizeof(*info) && info->width > 0 && info->height > 0);
    check("describe-format", (info->formats & REP_DISPLAY_FORMAT_RGB565) != 0);
    uint32_t shorter = info->width < info->height ? info->width : info->height;
    if (info->shape == REP_DISPLAY_SHAPE_ROUND) {
        uint32_t radius = info->visible_radius;
        uint32_t half = radius - info->safe_inset;
        /* The safe square is inside the circle, and one more pixel is not. */
        check("describe-round", radius == shorter / 2U && info->safe_inset < radius &&
                                    2U * half * half <= radius * radius &&
                                    2U * (half + 1U) * (half + 1U) > radius * radius);
    } else {
        check("describe-rect", info->shape == REP_DISPLAY_SHAPE_RECT && info->visible_radius == 0);
    }
    rep_display_info_t small;
    small.struct_size = 8;
    check("describe-small", display->describe(instance, &small) == REP_ERR_INVALID);
    check("describe-null", display->describe(instance, (rep_display_info_t *)0) == REP_ERR_INVALID);
    rep_handle_t refused = 7;
    check("subscribe-topic", display->subscribe(instance, 99, 0, &refused) == REP_ERR_INVALID && refused == 0);
    check("subscribe-flags",
          display->subscribe(instance, REP_DISPLAY_TOPIC_STATE, 1, &refused) == REP_ERR_INVALID && refused == 0);
}

static void state_checks(void)
{
    int32_t status = read_state();
    check("state-read", status == REP_OK);
    check("state-on", diag.state.state == REP_DISPLAY_ON && diag.state.revision != 0);
    check("state-flags", diag.state.flags == 0);
    check("state-brightness", (diag.display_features & REP_DISPLAY_F_BRIGHTNESS) == 0 ||
                                  (diag.state.brightness >= 1 && diag.state.brightness <= 100));
    check("state-time", diag.state.changed_us <= now_us());
    diag.user_brightness = diag.state.brightness;
    uint64_t begin = now_us();
    for (uint32_t i = 0; i < STATE_CALLS; i++) {
        (void)read_state();
    }
    diag.state_ns = (uint32_t)((now_us() - begin) * 1000U / STATE_CALLS);
}

static void lease_checks(void)
{
    rep_handle_t refused = 7;
    check("lease-kind", power->acquire_lease(instance, 3, 0, &refused) == REP_ERR_INVALID && refused == 0);
    check("lease-value", power->acquire_lease(instance, REP_POWER_LEASE_BRIGHTNESS, 101, &refused) ==
                             REP_ERR_INVALID && refused == 0);
    check("lease-keep-value",
          power->acquire_lease(instance, REP_POWER_LEASE_KEEP_SCREEN_ON, 1, &refused) == REP_ERR_INVALID);
    /* The leased level must differ from the user's, or the effect is invisible. */
    uint32_t percent = diag.user_brightness == LEASE_PERCENT ? LEASE_PERCENT + 10U : LEASE_PERCENT;
    diag.acquired_us = now_us();
    check("lease-bright", power->acquire_lease(instance, REP_POWER_LEASE_BRIGHTNESS, percent, &diag.bright) ==
                              REP_OK && diag.bright != 0);
    check("lease-keep",
          power->acquire_lease(instance, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &diag.keep) == REP_OK && diag.keep != 0);
    check("lease-busy",
          power->acquire_lease(instance, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &refused) == REP_ERR_BUSY && refused == 0);
    check("renew-stale", power->renew_lease(instance, diag.subscription) == REP_ERR_STALE);
}

/* ---- phases ----------------------------------------------------------- */

static void state_event(const rep_event_v4_t *event)
{
    rep_display_state_event_t payload;
    copy(&payload, event->data, sizeof(payload));
    uint64_t now = now_us();
    diag.events++;
    if ((event->flags & REP_EVENT_F_COALESCED) != 0) {
        diag.coalesced++;
    }
    check("event-handle", event->handle == diag.subscription);
    check("event-length", event->payload_length == sizeof(payload));
    check("event-time", event->monotonic_us <= now && now - event->monotonic_us < 1000000U);
    /* state() never goes back behind an event already posted. */
    int32_t status = read_state();
    check("event-state", status == REP_OK && diag.state.revision >= event->revision);
    if (diag.state.revision == event->revision) {
        check("event-matches", diag.state.state == payload.state && diag.state.brightness == payload.brightness &&
                                   diag.state.flags == payload.flags);
    }
    check("event-off-dark", payload.state != REP_DISPLAY_OFF || payload.brightness == 0);

    const uint8_t both = REP_DISPLAY_KEPT_ON | REP_DISPLAY_LEASED_BRIGHTNESS;
    if (diag.phase == PHASE_APPLY && payload.state == REP_DISPLAY_ON && (payload.flags & both) == both) {
        diag.applied_us = now - diag.acquired_us;
        check("applied-prompt", diag.applied_us <= APPLIED_MAX_US);
        check("applied-level", diag.user_brightness == LEASE_PERCENT ? payload.brightness == LEASE_PERCENT + 10U
                                                                      : payload.brightness == LEASE_PERCENT);
        uint64_t begin = now_us();
        for (uint32_t i = 0; i < 100U; i++) {
            (void)power->renew_lease(instance, diag.bright);
        }
        diag.renew_ns = (uint32_t)((now_us() - begin) * 10U);
        check("renew", power->renew_lease(instance, diag.bright) == REP_OK);
        /* Released by closing: no end event follows. */
        diag.released_at_us = now_us();
        check("release", core->handle_close(instance, diag.bright) == REP_OK);
        check("release-stale", power->renew_lease(instance, diag.bright) == REP_ERR_STALE);
        diag.bright = 0;
        diag.phase = PHASE_RELEASE;
    } else if (diag.phase == PHASE_RELEASE && (payload.flags & REP_DISPLAY_LEASED_BRIGHTNESS) == 0) {
        diag.released_us = now - diag.released_at_us;
        check("released-level", payload.brightness == diag.user_brightness);
        check("released-kept", (payload.flags & REP_DISPLAY_KEPT_ON) != 0);
        diag.phase = PHASE_OFF;
        log_line("DIAG display ready for screen-off");
    } else if (diag.phase == PHASE_OFF && payload.state == REP_DISPLAY_OFF) {
        diag.off_seen_us = now;
        check("off-unkept", (payload.flags & REP_DISPLAY_KEPT_ON) == 0);
        diag.phase = PHASE_ON;
    } else if (diag.phase == PHASE_ON && payload.state == REP_DISPLAY_ON) {
        check("on-level", payload.brightness == diag.user_brightness && payload.flags == 0);
        check("keep-ended", diag.keep == 0);
        diag.phase = PHASE_DONE;
        write_report();
    }
}

static void lease_end(const rep_event_v4_t *event)
{
    rep_power_lease_end_t payload;
    copy(&payload, event->data, sizeof(payload));
    check("end-terminal", (event->flags & REP_EVENT_F_TERMINAL) != 0);
    check("end-length", event->payload_length == sizeof(payload));
    check("end-handle", event->handle == diag.keep && payload.kind == REP_POWER_LEASE_KEEP_SCREEN_ON);
    diag.keep_end_status = event->status;
    diag.keep_end_reason = payload.reason;
    check("end-user", event->status == REP_ERR_UNAVAILABLE && payload.reason == REP_POWER_LEASE_USER);
    check("end-close", core->handle_close(instance, diag.keep) == REP_OK);
    diag.keep = 0;
    if (diag.off_seen_us != 0) {
        diag.off_us = now_us() - diag.off_seen_us;
    }
    /* The user wins for the rest of this instance. */
    rep_handle_t refused = 7;
    diag.denied_status = power->acquire_lease(instance, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &refused);
    check("denied", diag.denied_status == REP_ERR_DENIED && refused == 0);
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
    if (core->timer_start(instance, TIMEOUT_US, REP_TIMER_F_ONE_SHOT, &diag.timeout) != REP_OK) {
        return REP_ERR_LIMIT;
    }
    rep_service_info_t info;
    info.struct_size = sizeof(info);
    check("display-info", core->service_info(instance, REP_SVC_DISPLAY, &info) == REP_OK &&
                              info.state == REP_SVC_PRESENT);
    diag.display_features = info.features[0];
    table = (const void *)0;
    check("display-get", core->service_get(instance, REP_SVC_DISPLAY, 1, 0, &table) == REP_OK);
    display = table;
    if (display == (const void *)0) {
        write_report();
        return REP_OK;
    }
    check("display-table", display->header.service == REP_SVC_DISPLAY &&
                               display->header.struct_size >= sizeof(*display));
    check("display-features", (diag.display_features & REP_DISPLAY_F_STATE) != 0);
    geometry_checks();
    state_checks();
    check("subscribe", display->subscribe(instance, REP_DISPLAY_TOPIC_STATE, 0, &diag.subscription) == REP_OK &&
                           diag.subscription != 0);

    info.struct_size = sizeof(info);
    const uint32_t lease_bits = REP_POWER_F_LEASE_KEEP_SCREEN_ON | REP_POWER_F_LEASE_BRIGHTNESS;
    if (core->service_info(instance, REP_SVC_POWER, &info) == REP_OK && info.state == REP_SVC_PRESENT &&
        info.major_max == 1U && info.minor_of_max >= 1U &&
        (info.features[0] & lease_bits) == lease_bits) {
        diag.power_features = info.features[0];
        table = (const void *)0;
        check("power-get", core->service_get(instance, REP_SVC_POWER, 1, 1, &table) == REP_OK);
        power = table;
    }
    if (power == (const void *)0) {
        /* No leases on this device: geometry and state only, and no fault. */
        diag.phase = PHASE_DONE;
        write_report();
        return REP_OK;
    }
    check("quiet-timer", core->timer_start(instance, QUIET_US, REP_TIMER_F_ONE_SHOT, &diag.quiet) == REP_OK);
    log_line("DIAG display started");
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_DISPLAY && event->kind == REP_DISPLAY_EVENT_STATE) {
        state_event(event);
    } else if (event->service == REP_SVC_POWER && event->kind == REP_EVENT_COMPLETED) {
        lease_end(event);
    } else if (event->service == REP_SVC_CORE && event->handle == diag.quiet && diag.phase == PHASE_START) {
        lease_checks();
        diag.phase = PHASE_APPLY;
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        check("timeout", diag.phase == PHASE_DONE);
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG display report written" : "DIAG display report-write FAIL");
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
