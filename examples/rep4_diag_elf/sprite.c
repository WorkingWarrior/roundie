/* ABI 4 draw resources diagnostic application (EXPERIMENTAL; ABI 4 is not
 * frozen; docs/rep4-diag.md, docs/device-services.md section 12.5).
 *
 * Built only from the public SDK: one ELF for every board. Its package
 * carries four resources (tools/hardware_validation/rep4_sprite_resources.py):
 * 0 an I4 background of 360 x 360, 1 an I8 sprite of 64 x 64 with transparent
 * corners and a translucent rim, 2 a copy of the sprite whose bytes the smoke
 * corrupts after packing, 3 an I4 tile of 16 x 16.
 *
 * on_start: RESOURCES offered, resource_load argument checks, loads of 0, 1,
 * 2, 3 and of a missing index 9. Completions: 0, 1 and 3 REP_OK with their
 * size and format, 2 REP_ERR_IO (digest), 9 REP_ERR_INVALID. Then a scene is
 * drawn only with resource_draw, paced by FRAME_DONE and double buffered as
 * rep4_draw: the background, the tile, and the sprite bouncing half outside
 * the canvas (clipping and transparency). After TIMEOUT_US the sprite handle
 * is closed and drawing it is STALE; "DIAG sprite report written" follows.
 *
 * sprite.txt, one "key=value" per line: instance, pass, fail, failed,
 * features, frames (FRAME_DONE events; they coalesce), busy, fps_x10 (of
 * those events), submitted, renders, draw_us_avg (a render), draw_us_max, load_us (submit
 * to the last completion), resource_bytes, present_us_avg, copy_us_avg,
 * done=1. */
#include "rep/rep4.h"
#include "rep/rep4_draw.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_DRAW, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 12000000U
#define SPRITE 64
#define FAILED_NAMES 200U
#define REPORT_BYTES 600U
#define LOADS 5U

static const rep_core_v1_t *core;
static const rep_draw_service_v1_t *draw;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

static const uint32_t load_index[LOADS] = {0, 1, 2, 3, 9};

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t features;
    rep_draw_info_t info;
    rep_handle_t canvas;
    rep_handle_t load[LOADS];
    int32_t load_status[LOADS];
    rep_draw_resource_t resource[LOADS];
    uint32_t completed;
    uint64_t load_started_us;
    uint64_t load_us;
    uint32_t resource_bytes;
    uint32_t submitted;
    int ready;
    uint32_t ready_index;
    uint32_t frames;
    uint32_t busy;
    int32_t sprite_x;
    int32_t sprite_y;
    int32_t step_x;
    int32_t step_y;
    uint64_t first_us;
    uint64_t last_us;
    uint32_t renders;
    uint64_t draw_us;
    uint32_t draw_us_max;
    uint64_t present_us;
    uint64_t copy_us;
    int stopped;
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

static void log_line(const char *line)
{
    uint32_t length = 0;
    while (line[length] != '\0') {
        length++;
    }
    (void)core->log(instance, REP_LOG_INFO, line, length);
}

static uint64_t now_us(void)
{
    uint64_t now = 0;
    (void)core->monotonic_us(instance, &now);
    return now;
}

/* ---- report ----------------------------------------------------------- */

static void write_report(void)
{
    if (diag.report_write != 0) {
        return;
    }
    diag.stopped = 1;
    /* A closed resource handle no longer names the resource. */
    if (diag.load_status[1] == REP_OK) {
        check("close", core->handle_close(instance, diag.load[1]) == REP_OK);
        rep_draw_frame_t frame;
        frame.struct_size = sizeof(frame);
        if (draw->frame_acquire(instance, diag.canvas, &frame) == REP_OK) {
            check("draw-closed", draw->resource_draw(instance, diag.canvas, frame.index, diag.load[1], 0, 0) ==
                                     REP_ERR_STALE);
        }
    }
    uint32_t presented = diag.frames != 0 ? diag.frames : 1U;
    uint32_t renders = diag.renders != 0 ? diag.renders : 1U;
    uint64_t span = diag.last_us - diag.first_us;
    report_length = 0;
    field("instance", instance);
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("features", diag.features);
    field("frames", diag.frames);
    field("busy", diag.busy);
    field("fps_x10", span != 0 && diag.frames > 1U ? (int64_t)((uint64_t)(diag.frames - 1U) * 10000000U / span) : 0);
    field("submitted", diag.submitted);
    field("renders", diag.renders);
    field("draw_us_avg", (int64_t)(diag.draw_us / renders));
    field("draw_us_max", diag.draw_us_max);
    field("load_us", (int64_t)diag.load_us);
    field("resource_bytes", diag.resource_bytes);
    field("present_us_avg", (int64_t)(diag.present_us / presented));
    field("copy_us_avg", (int64_t)(diag.copy_us / presented));
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "sprite.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG sprite report-write FAIL");
    }
}

/* ---- scene ------------------------------------------------------------ */

static void render(const rep_draw_frame_t *frame)
{
    int32_t ok = draw->resource_draw(instance, diag.canvas, frame->index, diag.load[0], 0, 0);
    for (int32_t y = 8; y < 64; y += 20) {
        ok |= draw->resource_draw(instance, diag.canvas, frame->index, diag.load[3], (int32_t)frame->width - 40,
                                  y);
    }
    ok |= draw->resource_draw(instance, diag.canvas, frame->index, diag.load[1], diag.sprite_x, diag.sprite_y);
    if (ok != REP_OK) {
        check("render", 0);
    }
}

static void move_sprite(void)
{
    diag.sprite_x += diag.step_x;
    diag.sprite_y += diag.step_y;
    if (diag.sprite_x < -SPRITE / 2 || diag.sprite_x > (int32_t)diag.info.width - SPRITE / 2) {
        diag.step_x = -diag.step_x;
    }
    if (diag.sprite_y < -SPRITE / 2 || diag.sprite_y > (int32_t)diag.info.height - SPRITE / 2) {
        diag.step_y = -diag.step_y;
    }
}

static void pump(void)
{
    for (uint32_t round = 0; round < 2U; round++) {
        if (diag.ready) {
            int32_t result = draw->frame_submit(instance, diag.canvas, diag.ready_index, (const rep_draw_rect_t *)0);
            if (result == REP_ERR_BUSY) {
                diag.busy++;
                return;
            }
            check("next-submit", result == REP_OK);
            diag.ready = 0;
            diag.submitted++;
        }
        rep_draw_frame_t frame;
        frame.struct_size = sizeof(frame);
        if (draw->frame_acquire(instance, diag.canvas, &frame) != REP_OK) {
            return;
        }
        uint64_t started = now_us();
        move_sprite();
        render(&frame);
        uint32_t spent = (uint32_t)(now_us() - started);
        diag.renders++;
        diag.draw_us += spent;
        if (spent > diag.draw_us_max) {
            diag.draw_us_max = spent;
        }
        diag.ready = 1;
        diag.ready_index = frame.index;
    }
}

/* ---- checks ----------------------------------------------------------- */

static void static_checks(void)
{
    diag.info.struct_size = sizeof(diag.info);
    check("describe", draw->describe(instance, &diag.info) == REP_OK);
    check("attach", draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, 2, &diag.canvas) == REP_OK);
    check("load-null", draw->resource_load(instance, 0, (rep_handle_t *)0) == REP_ERR_INVALID);
    diag.load_started_us = now_us();
    for (uint32_t i = 0; i < LOADS; i++) {
        diag.load_status[i] = 1; /* pending */
        check("load", draw->resource_load(instance, load_index[i], &diag.load[i]) == REP_OK && diag.load[i] != 0);
    }
    rep_draw_frame_t frame;
    frame.struct_size = sizeof(frame);
    check("acquire", draw->frame_acquire(instance, diag.canvas, &frame) == REP_OK);
    /* Not a resource: the canvas handle, a forged one. */
    check("draw-canvas", draw->resource_draw(instance, diag.canvas, frame.index, diag.canvas, 0, 0) == REP_ERR_STALE);
    check("draw-forged", draw->resource_draw(instance, diag.canvas, frame.index, 0x7FFFFFF0U, 0, 0) == REP_ERR_STALE);
    diag.ready = 0;
    diag.ready_index = frame.index;
}

/* All loads completed: the scene starts with the acquired frame. */
static void loads_done(void)
{
    diag.load_us = now_us() - diag.load_started_us;
    check("bg", diag.load_status[0] == REP_OK && diag.resource[0].width == 360 && diag.resource[0].height == 360 &&
                    diag.resource[0].format == REP_DRAW_RESOURCE_I4);
    check("sprite", diag.load_status[1] == REP_OK && diag.resource[1].width == SPRITE &&
                        diag.resource[1].format == REP_DRAW_RESOURCE_I8);
    check("corrupt", diag.load_status[2] == REP_ERR_IO);
    check("tile", diag.load_status[3] == REP_OK && diag.resource[3].width == 16);
    check("missing", diag.load_status[4] == REP_ERR_INVALID);
    for (uint32_t i = 0; i < LOADS; i++) {
        if (diag.load_status[i] == REP_OK) {
            diag.resource_bytes += diag.resource[i].bytes;
        }
    }
    /* A failed load names no resource. */
    check("draw-failed", draw->resource_draw(instance, diag.canvas, diag.ready_index, diag.load[2], 0, 0) ==
                             REP_ERR_STALE);
    check("draw-frame", draw->resource_draw(instance, diag.canvas, diag.ready_index ^ 1U, diag.load[1], 0, 0) ==
                            REP_ERR_INVALID);
    if (diag.load_status[0] != REP_OK || diag.load_status[1] != REP_OK || diag.load_status[3] != REP_OK) {
        write_report();
        return;
    }
    rep_draw_frame_t frame;
    frame.index = diag.ready_index;
    frame.width = diag.info.width;
    frame.height = diag.info.height;
    uint64_t started = now_us();
    render(&frame);
    diag.draw_us_max = (uint32_t)(now_us() - started);
    diag.ready = 1;
    log_line("DIAG sprite ready");
    pump();
}

/* ---- events ----------------------------------------------------------- */

static void frame_done(const rep_event_v4_t *event)
{
    rep_draw_frame_done_t done;
    const uint8_t *in = event->data;
    uint8_t *out = (uint8_t *)&done;
    for (uint32_t i = 0; i < sizeof(done); i++) {
        out[i] = in[i];
    }
    check("done-shape", event->handle == diag.canvas && event->payload_length == sizeof(done));
    uint64_t now = now_us();
    if (diag.frames == 0) {
        diag.first_us = now;
    }
    diag.last_us = now;
    diag.frames++;
    diag.present_us += done.present_us;
    diag.copy_us += done.copy_us;
    if (diag.stopped) {
        return;
    }
    pump();
}

static void load_completed(const rep_event_v4_t *event)
{
    for (uint32_t i = 0; i < LOADS; i++) {
        if (event->handle == diag.load[i] && diag.load_status[i] == 1) {
            diag.load_status[i] = event->status;
            if (event->status == REP_OK) {
                check("load-payload", event->payload_length == sizeof(rep_draw_resource_t));
                const uint8_t *in = event->data;
                uint8_t *out = (uint8_t *)&diag.resource[i];
                for (uint32_t j = 0; j < sizeof(rep_draw_resource_t); j++) {
                    out[j] = in[j];
                }
            }
            diag.completed++;
            if (diag.completed == LOADS) {
                loads_done();
            }
        }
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
    if (core->timer_start(instance, TIMEOUT_US, REP_TIMER_F_ONE_SHOT, &diag.timeout) != REP_OK) {
        return REP_ERR_LIMIT;
    }
    diag.sprite_x = 20;
    diag.sprite_y = 60;
    diag.step_x = 7;
    diag.step_y = 5;
    rep_service_info_t info;
    info.struct_size = sizeof(info);
    check("draw-info", core->service_info(instance, REP_SVC_DRAW, &info) == REP_OK && info.state == REP_SVC_PRESENT);
    diag.features = info.features[0];
    table = (const void *)0;
    check("draw-get", core->service_get(instance, REP_SVC_DRAW, 1, 0, &table) == REP_OK);
    draw = table;
    if (draw == (const void *)0 || (diag.features & REP_DRAW_F_RESOURCES) == 0) {
        check("draw-resources", 0);
        write_report();
        return REP_OK;
    }
    check("draw-table", draw->header.struct_size >= sizeof(*draw));
    static_checks();
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_DRAW && event->kind == REP_DRAW_EVENT_FRAME_DONE) {
        frame_done(event);
    } else if (event->service == REP_SVC_DRAW && event->kind == REP_EVENT_COMPLETED) {
        load_completed(event);
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG sprite report written" : "DIAG sprite report-write FAIL");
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
