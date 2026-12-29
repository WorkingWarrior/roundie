/* ABI 4 input service diagnostic application (EXPERIMENTAL; ABI 4 is not
 * frozen; docs/rep4-diag.md, docs/device-services.md section 12.4).
 *
 * Built only from the public SDK: one ELF for every board.
 *
 * on_start: discovery, describe and argument checks, latest() UNAVAILABLE
 * before the first gesture, one subscription, a second one BUSY. Then every
 * pointer event is checked: a new gesture id is larger than the last one; its
 * previous is the id before it and previous_end how that one ended (UP or
 * CANCEL); MOVE and the end keep the start; latest() agrees
 * with the event. Each gesture end is logged:
 *   "DIAG input gesture <id> end=<UP|CANCEL> recognized=<n> x=<x> y=<y>".
 * The report is written after TIMEOUT_US (touch the screen meanwhile; without
 * touches only the static checks run).
 *
 * input.txt, one "key=value" per line: instance, pass, fail, failed,
 * features, width, height, long_press_ms, swipe_min, events, coalesced,
 * gestures, ups, cancels, swipes, long_presses, latest_ns, done=1. */
#include "rep/rep4.h"
#include "rep/rep4_input.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_INPUT, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 20000000U
#define LATEST_CALLS 200U
#define FAILED_NAMES 160U
#define REPORT_BYTES 500U

static const rep_core_v1_t *core;
static const rep_input_service_v1_t *input;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t features;
    rep_input_info_t info;
    uint32_t events;
    uint32_t coalesced;
    uint32_t gesture;       /* the last gesture seen */
    uint16_t last_phase;    /* its last phase */
    int16_t start_x;
    int16_t start_y;
    uint32_t ups;
    uint32_t cancels;
    uint32_t swipes;
    uint32_t long_presses;
    uint32_t latest_ns;
    rep_handle_t subscription;
    rep_handle_t timeout;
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
    field("features", diag.features);
    field("width", diag.info.width);
    field("height", diag.info.height);
    field("long_press_ms", diag.info.long_press_ms);
    field("swipe_min", diag.info.swipe_min);
    field("events", diag.events);
    field("coalesced", diag.coalesced);
    field("gestures", diag.gesture);
    field("ups", diag.ups);
    field("cancels", diag.cancels);
    field("swipes", diag.swipes);
    field("long_presses", diag.long_presses);
    field("latest_ns", diag.latest_ns);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "input.txt", report, report_length, &diag.report_write) != REP_OK) {
        char line[] = "DIAG input report-write FAIL";
        (void)core->log(instance, REP_LOG_INFO, line, sizeof(line) - 1U);
    }
}

/* ---- checks ----------------------------------------------------------- */

static void static_checks(void)
{
    rep_input_info_t *info = &diag.info;
    info->struct_size = sizeof(*info);
    check("describe", input->describe(instance, info) == REP_OK);
    check("describe-size", info->struct_size == sizeof(*info) && info->width > 0 && info->height > 0 &&
                               info->pointers == 1U && info->buttons == 0U);
    check("describe-gestures", info->long_press_ms > 0U && info->swipe_min > 0U);
    rep_input_info_t small;
    small.struct_size = 8;
    check("describe-small", input->describe(instance, &small) == REP_ERR_INVALID);
    check("describe-null", input->describe(instance, (rep_input_info_t *)0) == REP_ERR_INVALID);

    rep_handle_t refused = 7;
    check("subscribe-flags", input->subscribe(instance, 1, &refused) == REP_ERR_INVALID && refused == 0);
    check("subscribe-null", input->subscribe(instance, 0, (rep_handle_t *)0) == REP_ERR_INVALID);
    rep_input_pointer_t latest;
    latest.struct_size = sizeof(latest);
    check("latest-unsubscribed", input->latest(instance, &latest) == REP_ERR_UNAVAILABLE && latest.gesture == 0);
    check("subscribe", input->subscribe(instance, 0, &diag.subscription) == REP_OK && diag.subscription != 0);
    refused = 7;
    check("subscribe-busy", input->subscribe(instance, 0, &refused) == REP_ERR_BUSY && refused == 0);
    latest.struct_size = sizeof(latest);
    check("latest-before", input->latest(instance, &latest) == REP_ERR_UNAVAILABLE && latest.gesture == 0);

    uint64_t started = now_us();
    for (uint32_t i = 0; i < LATEST_CALLS; i++) {
        latest.struct_size = sizeof(latest);
        (void)input->latest(instance, &latest);
    }
    diag.latest_ns = (uint32_t)((now_us() - started) * 1000U / LATEST_CALLS);
}

static void log_end(uint32_t gesture, const rep_input_pointer_event_t *pointer)
{
    char line[REP_LOG_MAX_BYTES];
    uint32_t length = 0;
    text(line, sizeof(line), &length, "DIAG input gesture ");
    number(line, sizeof(line), &length, gesture);
    text(line, sizeof(line), &length, pointer->phase == REP_INPUT_PHASE_UP ? " end=UP" : " end=CANCEL");
    text(line, sizeof(line), &length, " recognized=");
    number(line, sizeof(line), &length, pointer->recognized);
    text(line, sizeof(line), &length, " x=");
    number(line, sizeof(line), &length, pointer->x);
    text(line, sizeof(line), &length, " y=");
    number(line, sizeof(line), &length, pointer->y);
    (void)core->log(instance, REP_LOG_INFO, line, length);
}

static int ended(uint16_t phase)
{
    return phase == REP_INPUT_PHASE_UP || phase == REP_INPUT_PHASE_CANCEL;
}

static void pointer_event(const rep_event_v4_t *event)
{
    rep_input_pointer_event_t pointer;
    copy(&pointer, event->data, sizeof(pointer));
    diag.events++;
    if ((event->flags & REP_EVENT_F_COALESCED) != 0) {
        diag.coalesced++;
    }
    check("event-shape", event->handle == diag.subscription && event->payload_length == sizeof(pointer) &&
                             pointer.x >= 0 && pointer.y >= 0 && pointer.x < (int32_t)diag.info.width &&
                             pointer.y < (int32_t)diag.info.height);
    if (event->correlation != diag.gesture) {
        /* A new gesture: the previous one ended, even when its end event was
         * coalesced away. */
        check("gesture-next", event->correlation > diag.gesture);
        check("gesture-previous", pointer.previous == event->correlation - 1U &&
                                      (pointer.previous == 0 ? pointer.previous_end == 0 : ended(pointer.previous_end)));
        if (diag.gesture != 0 && !ended(diag.last_phase) && event->correlation == diag.gesture + 1U) {
            /* Its end only reached us here: count it. */
            if (pointer.previous_end == REP_INPUT_PHASE_UP) {
                diag.ups++;
            } else {
                diag.cancels++;
            }
        }
        diag.gesture = event->correlation;
        diag.start_x = pointer.start_x;
        diag.start_y = pointer.start_y;
        diag.last_phase = 0;
    } else {
        check("gesture-open", !ended(diag.last_phase));
        check("gesture-start", pointer.start_x == diag.start_x && pointer.start_y == diag.start_y);
    }
    check("phase", pointer.phase >= REP_INPUT_PHASE_DOWN && pointer.phase <= REP_INPUT_PHASE_CANCEL);
    if (pointer.recognized == REP_INPUT_GESTURE_LONG_PRESS && pointer.phase == REP_INPUT_PHASE_MOVE) {
        diag.long_presses++;
    }
    if (pointer.phase == REP_INPUT_PHASE_UP) {
        diag.ups++;
        if (pointer.recognized >= REP_INPUT_GESTURE_SWIPE_LEFT && pointer.recognized <= REP_INPUT_GESTURE_SWIPE_DOWN) {
            diag.swipes++;
        }
    } else if (pointer.phase == REP_INPUT_PHASE_CANCEL) {
        diag.cancels++;
    }
    if (ended(pointer.phase)) {
        log_end(event->correlation, &pointer);
    }
    diag.last_phase = pointer.phase;

    rep_input_pointer_t latest;
    latest.struct_size = sizeof(latest);
    check("latest", input->latest(instance, &latest) == REP_OK && latest.gesture >= event->correlation);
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
    check("input-info", core->service_info(instance, REP_SVC_INPUT, &info) == REP_OK &&
                            info.state == REP_SVC_PRESENT);
    diag.features = info.features[0];
    table = (const void *)0;
    check("input-get", core->service_get(instance, REP_SVC_INPUT, 1, 0, &table) == REP_OK);
    input = table;
    if (input == (const void *)0) {
        write_report();
        return REP_OK;
    }
    check("input-table", input->header.service == REP_SVC_INPUT && input->header.struct_size >= sizeof(*input));
    check("input-features", (diag.features & REP_INPUT_F_POINTER) != 0 && (diag.features & REP_INPUT_F_BUTTONS) == 0);
    static_checks();
    char line[] = "DIAG input ready";
    (void)core->log(instance, REP_LOG_INFO, line, sizeof(line) - 1U);
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_INPUT && event->kind == REP_INPUT_EVENT_POINTER) {
        pointer_event(event);
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        char ok[] = "DIAG input report written";
        char fail[] = "DIAG input report-write FAIL";
        if (event->status == REP_OK) {
            (void)core->log(instance, REP_LOG_INFO, ok, sizeof(ok) - 1U);
        } else {
            (void)core->log(instance, REP_LOG_INFO, fail, sizeof(fail) - 1U);
        }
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
