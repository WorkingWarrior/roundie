/* ABI 4 ui diagnostic application (EXPERIMENTAL; ABI 4 is not frozen;
 * docs/rep4-diag.md, docs/device-services.md section 12.2).
 *
 * Built only from the public SDK: one ELF for every board.
 *
 * on_start: the ui service and describe(); view_open (flags, a second view
 * BUSY, a draw canvas BUSY while the view is open); create of LABEL, BUTTON,
 * LIST, ARC_SLIDER, EDGE_BUTTON, CLOCK_HANDS and a second LABEL, then LIMIT;
 * refusals (reserved field, a forged view, a second ARC_SLIDER, text too
 * long, an unknown widget, VISIBLE 2, text on the slider, the view's
 * visibility); the view's colour. After LATE_US (the bridge's queue of 12
 * has drained): set VALUE and widget_state's requested value; draw's
 * canvas_attach to the button (INVALID), to an unknown id (STALE) and to the
 * CANVAS widget (140 x 64 at the top), then solid frames paced by
 * FRAME_DONE until the report. It logs "DIAG ui ready gen=G button=B list=L slider=S edge=E" so
 * the smoke can inject input through the bridge diagnostics (UI PRESS, UI
 * VALUE; not touch).
 *
 * Every input event is checked (widget, kind, activations not decreasing).
 * After TIMEOUT_US: widget_state of the button, list, slider and edge
 * button, then the view handle is closed and a later set is STALE, and
 * ui.txt is written, one "key=value" per line: instance, pass, fail, failed,
 * features, events, coalesced, button, edge, list, slider (activations or
 * committed values as seen by widget_state), latency_us_max (input to
 * delivery), canvas_frames (FRAME_DONE events), canvas_busy, done=1. */
#include "rep/rep4.h"
#include "rep/rep4_draw.h"
#include "rep/rep4_storage.h"
#include "rep/rep4_ui.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_UI, 1, 0, REP_UI_F_WIDGETS | REP_UI_F_ROUND | REP_UI_F_CANVAS, 0),
              REP4_REQUIRE(REP_SVC_DRAW, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 10000000U
#define LATE_US 300000U
#define FAILED_NAMES 200U
#define REPORT_BYTES 400U

static const rep_core_v1_t *core;
static const rep_ui_service_v1_t *ui;
static const rep_draw_service_v1_t *draw;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

enum { LABEL, BUTTON, LIST, SLIDER, EDGE, CANVAS, CLOCK, WIDGETS }; /* CANVAS before the last: its second create meets the bridge, not LIMIT */

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t features;
    rep_handle_t view;
    uint32_t widget[WIDGETS];
    uint32_t activations[WIDGETS];
    uint32_t events;
    uint32_t coalesced;
    uint64_t latency_max_us;
    int32_t state[WIDGETS];
    rep_handle_t canvas;
    uint32_t canvas_width;
    uint32_t canvas_height;
    uint32_t canvas_frames;
    uint32_t canvas_busy;
    int stopped;
    rep_handle_t timeout;
    rep_handle_t late;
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

static void log_text(const char *line, uint32_t length)
{
    (void)core->log(instance, REP_LOG_INFO, line, length);
}

static void log_line(const char *line)
{
    uint32_t length = 0;
    while (line[length] != '\0') {
        length++;
    }
    log_text(line, length);
}

static uint64_t now_us(void)
{
    uint64_t now = 0;
    (void)core->monotonic_us(instance, &now);
    return now;
}

static void copy_text(rep_ui_spec_t *spec, const char *value)
{
    uint32_t length = 0;
    while (value[length] != '\0' && length < REP_UI_TEXT_MAX) {
        spec->text[length] = value[length];
        length++;
    }
    spec->text_length = length;
}

static rep_ui_spec_t spec_of(uint16_t type, int16_t x, int16_t y, int16_t width, int16_t height, const char *value)
{
    rep_ui_spec_t spec;
    unsigned char *bytes = (unsigned char *)&spec;
    for (uint32_t i = 0; i < sizeof(spec); i++) {
        bytes[i] = 0;
    }
    spec.struct_size = sizeof(spec);
    spec.type = type;
    spec.x = x;
    spec.y = y;
    spec.width = width;
    spec.height = height;
    copy_text(&spec, value);
    return spec;
}

/* ---- report ----------------------------------------------------------- */

static int32_t state_value(uint32_t index, int activations)
{
    rep_ui_widget_state_t state;
    state.struct_size = sizeof(state);
    if (ui->widget_state(instance, diag.widget[index], &state) != REP_OK) {
        check("state", 0);
        return -1;
    }
    return activations ? (int32_t)state.activations : state.committed;
}

static void write_report(void)
{
    if (diag.report_write != 0) {
        return;
    }
    int32_t button = state_value(BUTTON, 1);
    int32_t edge = state_value(EDGE, 1);
    int32_t list = state_value(LIST, 0);
    int32_t slider = state_value(SLIDER, 0);
    check("button-count", (uint32_t)button == diag.activations[BUTTON]);
    diag.stopped = 1;
    if (diag.canvas != 0) {
        check("canvas-close", core->handle_close(instance, diag.canvas) == REP_OK);
    }
    /* The view handle closes: its widgets are no longer the caller's. */
    check("view-close", core->handle_close(instance, diag.view) == REP_OK);
    check("set-closed", ui->set(instance, diag.widget[LABEL], REP_UI_PROP_VISIBLE, 0) == REP_ERR_STALE);
    rep_ui_widget_state_t state;
    state.struct_size = sizeof(state);
    check("state-closed", ui->widget_state(instance, diag.widget[BUTTON], &state) == REP_ERR_STALE);
    report_length = 0;
    field("instance", instance);
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("features", diag.features);
    field("events", diag.events);
    field("coalesced", diag.coalesced);
    field("button", button);
    field("edge", edge);
    field("list", list);
    field("slider", slider);
    field("latency_us_max", (int64_t)diag.latency_max_us);
    field("canvas_frames", diag.canvas_frames);
    field("canvas_busy", diag.canvas_busy);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "ui.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG ui report-write FAIL");
    }
}

/* ---- checks ----------------------------------------------------------- */

static void static_checks(void)
{
    rep_ui_info_t info;
    info.struct_size = sizeof(info);
    check("describe", ui->describe(instance, &info) == REP_OK && info.width == 360 && info.height == 360 &&
                          info.widgets == REP_UI_VIEW_WIDGETS && info.text_max == REP_UI_TEXT_MAX);

    rep_handle_t other = 0;
    check("view-flags", ui->view_open(instance, 1, &other) == REP_ERR_INVALID);
    check("view-open", ui->view_open(instance, 0, &diag.view) == REP_OK && diag.view != 0);
    check("view-second", ui->view_open(instance, 0, &other) == REP_ERR_BUSY);

    const void *table = (const void *)0;
    if (core->service_get(instance, REP_SVC_DRAW, 1, 0, &table) == REP_OK) {
        draw = table;
        rep_handle_t canvas = 0;
        check("draw-busy", draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, 1, &canvas) == REP_ERR_BUSY);
    }

    rep_ui_spec_t spec[WIDGETS];
    spec[LABEL] = spec_of(REP_UI_TYPE_LABEL, 60, 70, 240, 60, "REP4 ui");
    spec[LABEL].options = REP_UI_OPT_FONT_LARGE;
    spec[BUTTON] = spec_of(REP_UI_TYPE_BUTTON, 120, 140, 120, 56, "Press");
    spec[LIST] = spec_of(REP_UI_TYPE_LIST, 90, 205, 180, 80, "one\ntwo\nthree");
    spec[SLIDER] = spec_of(REP_UI_TYPE_ARC_SLIDER, 0, 0, 0, 0, "");
    spec[SLIDER].minimum = -100;
    spec[SLIDER].maximum = 100;
    spec[EDGE] = spec_of(REP_UI_TYPE_EDGE_BUTTON, 0, 0, 0, 0, "Edge");
    spec[CLOCK] = spec_of(REP_UI_TYPE_CLOCK_HANDS, 0, 0, 0, 0, "");
    spec[CLOCK].options = REP_UI_OPT_NO_SECONDS;
    spec[CLOCK].value = 3600;
    spec[CANVAS] = spec_of(REP_UI_TYPE_CANVAS, 110, 0, 140, 64, "");

    uint32_t widget = 0;
    rep_ui_spec_t bad = spec[LABEL];
    bad.reserved = 1;
    check("create-reserved", ui->create(instance, diag.view, &bad, &widget) == REP_ERR_INVALID && widget == 0);
    check("create-forged", ui->create(instance, diag.view + 1U, &spec[LABEL], &widget) == REP_ERR_STALE);
    bad = spec[LABEL];
    bad.width = 0;
    check("create-format", ui->create(instance, diag.view, &bad, &widget) == REP_ERR_INVALID);
    for (uint32_t i = 0; i < WIDGETS; i++) {
        int32_t result = ui->create(instance, diag.view, &spec[i], &diag.widget[i]);
        if (result != REP_OK || diag.widget[i] == 0) {
            check("create", 0);
        }
        if (i == CANVAS) {
            check("create-second-canvas", ui->create(instance, diag.view, &spec[CANVAS], &widget) == REP_ERR_INVALID);
        }
        if (i == SLIDER) {
            check("create-second-slider", ui->create(instance, diag.view, &spec[SLIDER], &widget) == REP_ERR_INVALID);
        }
    }
    check("create-limit", ui->create(instance, diag.view, &spec[LABEL], &widget) == REP_ERR_LIMIT);

    char long_text[REP_UI_TEXT_MAX + 1U];
    for (uint32_t i = 0; i < sizeof(long_text); i++) {
        long_text[i] = 'x';
    }
    check("text-long", ui->set_text(instance, diag.widget[LABEL], long_text, sizeof(long_text)) == REP_ERR_INVALID);
    check("text-max", ui->set_text(instance, diag.widget[LABEL], long_text, REP_UI_TEXT_MAX) == REP_OK);
    check("text", ui->set_text(instance, diag.widget[LABEL], "ui 1.0", 6) == REP_OK);
    check("text-slider", ui->set_text(instance, diag.widget[SLIDER], "x", 1) == REP_ERR_INVALID);
    check("set-unknown", ui->set(instance, 12345U, REP_UI_PROP_VISIBLE, 1) == REP_ERR_STALE);
    check("set-visible-2", ui->set(instance, diag.widget[LABEL], REP_UI_PROP_VISIBLE, 2) == REP_ERR_INVALID);
    check("set-view-visible", ui->set(instance, 0, REP_UI_PROP_VISIBLE, 0) == REP_ERR_INVALID);
    check("set-view-color", ui->set(instance, 0, REP_UI_PROP_COLOR, 0x102030) == REP_OK);
    check("set-color", ui->set(instance, diag.widget[LABEL], REP_UI_PROP_COLOR, 0xffcc00) == REP_OK);
    if (core->timer_start(instance, LATE_US, REP_TIMER_F_ONE_SHOT, &diag.late) != REP_OK) {
        check("late-timer", 0);
    }
}

/* After the GUI task has drained the creates: the bridge's command queue
 * (12) is shorter than everything static_checks() submits in one callback;
 * a full queue is BUSY (backpressure), not an error of the request. */
/* One frame into the CANVAS widget: a solid colour that changes per frame. */
static void canvas_draw(void)
{
    if (diag.canvas == 0 || diag.stopped) {
        return;
    }
    rep_draw_frame_t frame;
    frame.struct_size = sizeof(frame);
    int32_t result = draw->frame_acquire(instance, diag.canvas, &frame);
    if (result == REP_ERR_BUSY) {
        diag.canvas_busy++;
        return;
    }
    if (result != REP_OK) {
        check("canvas-acquire", 0);
        return;
    }
    if (diag.canvas_frames == 0) {
        check("canvas-size", frame.width == diag.canvas_width && frame.height == diag.canvas_height);
    }
    uint16_t colour = (uint16_t)(0x001fU + ((diag.canvas_frames * 0x0841U) & 0xffe0U));
    for (uint32_t y = 0; y < frame.height; y++) {
        uint16_t *row = (uint16_t *)((uint8_t *)frame.pixels + y * frame.stride);
        for (uint32_t x = 0; x < frame.width; x++) {
            row[x] = x < 4U || y < 4U ? 0xffffU : colour;
        }
    }
    rep_draw_rect_t outside = {0, 0, (uint16_t)(frame.width + 1U), 1};
    if (diag.canvas_frames == 0) {
        check("canvas-outside", draw->frame_submit(instance, diag.canvas, frame.index, &outside) == REP_ERR_INVALID);
    }
    check("canvas-submit", draw->frame_submit(instance, diag.canvas, frame.index, (const rep_draw_rect_t *)0) ==
                               REP_OK);
}

static void canvas_checks(void)
{
    if (draw == (const void *)0) {
        check("canvas-draw", 0);
        return;
    }
    rep_handle_t canvas = 0;
    check("canvas-button", draw->canvas_attach(instance, diag.widget[BUTTON], REP_DRAW_FORMAT_RGB565, 2, &canvas) ==
                               REP_ERR_INVALID);
    check("canvas-unknown", draw->canvas_attach(instance, 12345U, REP_DRAW_FORMAT_RGB565, 2, &canvas) ==
                                REP_ERR_STALE);
    check("canvas-attach", draw->canvas_attach(instance, diag.widget[CANVAS], REP_DRAW_FORMAT_RGB565, 2,
                                               &diag.canvas) == REP_OK && diag.canvas != 0);
    diag.canvas_width = 140;
    diag.canvas_height = 64;
    canvas_draw();
}

static void late_checks(void)
{
    canvas_checks();
    check("set-value", ui->set(instance, diag.widget[SLIDER], REP_UI_PROP_VALUE, 10) == REP_OK);
    rep_ui_widget_state_t state;
    state.struct_size = sizeof(state);
    check("state-requested", ui->widget_state(instance, diag.widget[SLIDER], &state) == REP_OK &&
                                 state.requested == 10 && state.activations == 0);
    check("state-label", ui->widget_state(instance, diag.widget[LABEL], &state) == REP_OK &&
                             state.committed == 0 && state.pending == 0);

    char line[96];
    uint32_t length = 0;
    text(line, sizeof(line), &length, "DIAG ui ready gen=");
    number(line, sizeof(line), &length, instance);
    text(line, sizeof(line), &length, " button=");
    number(line, sizeof(line), &length, diag.widget[BUTTON]);
    text(line, sizeof(line), &length, " list=");
    number(line, sizeof(line), &length, diag.widget[LIST]);
    text(line, sizeof(line), &length, " slider=");
    number(line, sizeof(line), &length, diag.widget[SLIDER]);
    text(line, sizeof(line), &length, " edge=");
    number(line, sizeof(line), &length, diag.widget[EDGE]);
    log_text(line, length);
}

static void input(const rep_event_v4_t *event)
{
    rep_ui_input_event_t payload;
    unsigned char *bytes = (unsigned char *)&payload;
    for (uint32_t i = 0; i < sizeof(payload); i++) {
        bytes[i] = event->data[i];
    }
    diag.events++;
    if ((event->flags & REP_EVENT_F_COALESCED) != 0) {
        diag.coalesced++;
    }
    uint64_t now = now_us();
    if (now > event->monotonic_us && now - event->monotonic_us > diag.latency_max_us) {
        diag.latency_max_us = now - event->monotonic_us;
    }
    check("event-size", event->payload_length == sizeof(payload) && event->handle == diag.view);
    uint32_t index = WIDGETS;
    for (uint32_t i = 0; i < WIDGETS; i++) {
        if (diag.widget[i] == payload.widget) {
            index = i;
        }
    }
    if (index == WIDGETS) {
        check("event-widget", 0);
        return;
    }
    int button = index == BUTTON || index == EDGE;
    check("event-kind", payload.kind == (button ? REP_UI_INPUT_ACTIVATED : REP_UI_INPUT_VALUE));
    check("event-count", payload.activations > diag.activations[index]);
    diag.activations[index] = payload.activations;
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
    check("ui-info", core->service_info(instance, REP_SVC_UI, &info) == REP_OK && info.state == REP_SVC_PRESENT);
    diag.features = info.features[0];
    table = (const void *)0;
    check("ui-get", core->service_get(instance, REP_SVC_UI, 1, 0, &table) == REP_OK);
    ui = table;
    if (ui == (const void *)0 || ui->header.struct_size < sizeof(*ui)) {
        check("ui-table", 0);
        return REP_OK;
    }
    static_checks();
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_UI && event->kind == REP_UI_EVENT_INPUT) {
        input(event);
    } else if (event->service == REP_SVC_DRAW && event->kind == REP_DRAW_EVENT_FRAME_DONE) {
        diag.canvas_frames++;
        canvas_draw();
    } else if (event->service == REP_SVC_CORE && event->handle == diag.late && diag.late != 0) {
        late_checks();
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG ui report written" : "DIAG ui report-write FAIL");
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
