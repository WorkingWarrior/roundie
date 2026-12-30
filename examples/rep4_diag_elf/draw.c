/* ABI 4 draw service diagnostic application (EXPERIMENTAL; ABI 4 is not
 * frozen; docs/rep4-diag.md, docs/device-services.md section 12.5).
 *
 * Built only from the public SDK: one ELF for every board.
 *
 * on_start: discovery, describe and argument checks, one canvas with two
 * frames, a second canvas BUSY, both frames acquired and a third BUSY, bad
 * rectangles INVALID. Then a scene is drawn and presented frame after frame,
 * paced by FRAME_DONE: a gradient background and a translucent round sprite
 * that crosses the edges of the canvas (clipping and transparency), double
 * buffered: one frame is presented while the other is drawn. Each
 * FRAME_DONE is checked (handle, index, sequence). The report is written
 * after TIMEOUT_US and drawing stops; "DIAG draw report written" follows.
 *
 * draw.txt, one "key=value" per line: instance, pass, fail, failed, features,
 * width, height, frames_max, frame_bytes, frames (presented), busy (submits
 * refused while one was pending), fps_x10, draw_us_avg, draw_us_max,
 * present_us_avg, present_us_max, copy_us_avg, copy_us_max, done=1. */
#include "rep/rep4.h"
#include "rep/rep4_draw.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_DRAW, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 12000000U
#define SPRITE 64
#define FAILED_NAMES 160U
#define REPORT_BYTES 700U
#define INTERVALS 600U

static const rep_core_v1_t *core;
static const rep_draw_service_v1_t *draw;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t features;
    rep_draw_info_t info;
    rep_handle_t canvas;
    uint32_t submitted;      /* sequence of the last accepted submit */
    int ready;               /* a frame drawn, not submitted yet */
    uint32_t ready_index;
    uint32_t frames;
    uint32_t busy;
    int32_t sprite_x;
    int32_t sprite_y;
    int32_t step_x;
    int32_t step_y;
    uint64_t first_us;
    uint64_t last_us;
    uint64_t draw_us;
    uint32_t draw_us_max;
    uint64_t present_us;
    uint32_t present_us_max;
    uint64_t copy_us;
    uint32_t copy_us_max;
    int stopped;
    rep_handle_t timeout;
    rep_handle_t report_write;
} diag;

static char report[REPORT_BYTES];
static uint32_t intervals[INTERVALS]; /* between FRAME_DONE events */
static uint32_t interval_count;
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
    uint32_t presented = diag.frames != 0 ? diag.frames : 1U;
    uint64_t span = diag.last_us - diag.first_us;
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
    field("frames_max", diag.info.frames_max);
    field("frame_bytes", diag.info.frame_bytes);
    field("frames", diag.frames);
    field("busy", diag.busy);
    field("fps_x10", span != 0 && diag.frames > 1U ? (int64_t)((uint64_t)(diag.frames - 1U) * 10000000U / span) : 0);
    field("draw_us_avg", (int64_t)(diag.draw_us / presented));
    field("draw_us_max", diag.draw_us_max);
    field("present_us_avg", (int64_t)(diag.present_us / presented));
    field("present_us_max", diag.present_us_max);
    field("copy_us_avg", (int64_t)(diag.copy_us / presented));
    field("copy_us_max", diag.copy_us_max);
    for (uint32_t i = 1; i < interval_count; i++) {
        uint32_t value = intervals[i];
        uint32_t at = i;
        for (; at > 0 && intervals[at - 1U] > value; at--) {
            intervals[at] = intervals[at - 1U];
        }
        intervals[at] = value;
    }
    static const uint32_t percent[3] = {50, 95, 99};
    static const char *const names[3] = {"interval_us_p50", "interval_us_p95", "interval_us_p99"};
    for (uint32_t i = 0; i < 3U; i++) {
        field(names[i], interval_count != 0 ? intervals[(interval_count * percent[i] + 99U) / 100U - 1U] : 0);
    }
    field("intervals", interval_count);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "draw.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG draw report-write FAIL");
    }
}

/* ---- scene ------------------------------------------------------------ */

static uint16_t rgb565(uint32_t red, uint32_t green, uint32_t blue)
{
    return (uint16_t)(((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3));
}

/* `alpha` 0..256 of `top` over `under`. */
static uint16_t blend(uint16_t under, uint16_t top, uint32_t alpha)
{
    uint32_t red = ((top >> 11) * alpha + (under >> 11) * (256U - alpha)) >> 8;
    uint32_t green = (((top >> 5) & 63U) * alpha + ((under >> 5) & 63U) * (256U - alpha)) >> 8;
    uint32_t blue = ((top & 31U) * alpha + (under & 31U) * (256U - alpha)) >> 8;
    return (uint16_t)((red << 11) | (green << 5) | blue);
}

/* The background, then the sprite clipped to the canvas. */
static void render(const rep_draw_frame_t *frame)
{
    uint8_t *pixels = frame->pixels;
    for (uint32_t y = 0; y < frame->height; y++) {
        uint16_t *row = (uint16_t *)(void *)(pixels + y * frame->stride);
        uint16_t color = rgb565(y * 255U / frame->height, 40, 255U - y * 255U / frame->height);
        for (uint32_t x = 0; x < frame->width; x++) {
            row[x] = color;
        }
    }
    const int32_t radius = SPRITE / 2;
    for (int32_t dy = -radius; dy < radius; dy++) {
        int32_t y = diag.sprite_y + radius + dy;
        if (y < 0 || y >= (int32_t)frame->height) {
            continue;
        }
        uint16_t *row = (uint16_t *)(void *)(pixels + (uint32_t)y * frame->stride);
        for (int32_t dx = -radius; dx < radius; dx++) {
            int32_t x = diag.sprite_x + radius + dx;
            int32_t distance = dx * dx + dy * dy;
            if (x < 0 || x >= (int32_t)frame->width || distance >= radius * radius) {
                continue;
            }
            /* Opaque core, translucent rim. */
            uint32_t alpha = distance < (radius * radius) / 2 ? 256U : 128U;
            row[x] = blend(row[x], rgb565(255, 230, 40), alpha);
        }
    }
}

static void move_sprite(void)
{
    diag.sprite_x += diag.step_x;
    diag.sprite_y += diag.step_y;
    /* Bounce a half sprite outside the canvas: the edges clip it. */
    if (diag.sprite_x < -SPRITE / 2 || diag.sprite_x > (int32_t)diag.info.width - SPRITE / 2) {
        diag.step_x = -diag.step_x;
    }
    if (diag.sprite_y < -SPRITE / 2 || diag.sprite_y > (int32_t)diag.info.height - SPRITE / 2) {
        diag.step_y = -diag.step_y;
    }
}

/* Double buffering: submits the frame drawn ahead, then draws the next one
 * into the other frame while the system presents. */
static void pump(void)
{
    /* The second round submits at once when nothing was in flight. */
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
    rep_draw_info_t *info = &diag.info;
    info->struct_size = sizeof(*info);
    check("describe", draw->describe(instance, info) == REP_OK);
    check("describe-size", info->struct_size == sizeof(*info) && info->width > 0 && info->height > 0 &&
                               info->frames_max >= 1U && (info->formats & REP_DRAW_FORMAT_RGB565) != 0 &&
                               info->stride >= info->width * 2U && info->frame_bytes == info->stride * info->height);
    rep_draw_info_t small;
    small.struct_size = 8;
    check("describe-small", draw->describe(instance, &small) == REP_ERR_INVALID);
    check("describe-null", draw->describe(instance, (rep_draw_info_t *)0) == REP_ERR_INVALID);

    rep_handle_t refused = 7;
    /* No ui view is open: a widget id is stale. */
    check("attach-widget", draw->canvas_attach(instance, 1, REP_DRAW_FORMAT_RGB565, 2, &refused) == REP_ERR_STALE &&
                               refused == 0);
    check("attach-format", draw->canvas_attach(instance, 0, 0x80, 2, &refused) == REP_ERR_INVALID);
    check("attach-frames", draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, 0, &refused) == REP_ERR_INVALID &&
                               draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, info->frames_max + 1U,
                                                   &refused) == REP_ERR_INVALID);
    check("attach-null", draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, 2, (rep_handle_t *)0) ==
                             REP_ERR_INVALID);
    check("attach", draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, 2, &diag.canvas) == REP_OK &&
                        diag.canvas != 0);
    refused = 7;
    check("attach-busy", draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, 1, &refused) == REP_ERR_BUSY &&
                             refused == 0);

    rep_draw_frame_t first;
    rep_draw_frame_t second;
    rep_draw_frame_t third;
    first.struct_size = sizeof(first);
    second.struct_size = sizeof(second);
    third.struct_size = sizeof(third);
    check("acquire-stale", draw->frame_acquire(instance, diag.canvas + 1U, &first) == REP_ERR_STALE);
    check("acquire", draw->frame_acquire(instance, diag.canvas, &first) == REP_OK && first.pixels != (void *)0 &&
                         first.width == info->width && first.height == info->height && first.stride == info->stride &&
                         ((uintptr_t)first.pixels % info->alignment) == 0);
    check("acquire-second", draw->frame_acquire(instance, diag.canvas, &second) == REP_OK &&
                                second.index != first.index && second.pixels != first.pixels);
    check("acquire-busy", draw->frame_acquire(instance, diag.canvas, &third) == REP_ERR_BUSY);
    rep_draw_rect_t outside = {(int16_t)(info->width - 10U), 0, 11, 10};
    rep_draw_rect_t empty = {0, 0, 0, 10};
    rep_draw_rect_t negative = {-1, 0, 10, 10};
    check("submit-outside", draw->frame_submit(instance, diag.canvas, first.index, &outside) == REP_ERR_INVALID);
    check("submit-empty", draw->frame_submit(instance, diag.canvas, first.index, &empty) == REP_ERR_INVALID);
    check("submit-negative", draw->frame_submit(instance, diag.canvas, first.index, &negative) == REP_ERR_INVALID);
    check("submit-index", draw->frame_submit(instance, diag.canvas, 5, (const rep_draw_rect_t *)0) == REP_ERR_INVALID);

    /* The first frame, then a second submit while it may still be pending. */
    render(&first);
    check("submit", draw->frame_submit(instance, diag.canvas, first.index, (const rep_draw_rect_t *)0) == REP_OK);
    diag.submitted = 1;
    check("submit-again", draw->frame_submit(instance, diag.canvas, first.index, (const rep_draw_rect_t *)0) ==
                              REP_ERR_INVALID);
    render(&second);
    rep_draw_rect_t half = {0, 0, (uint16_t)info->width, (uint16_t)(info->height / 2U)};
    int32_t result = draw->frame_submit(instance, diag.canvas, second.index, &half);
    if (result == REP_ERR_BUSY) {
        diag.busy++;
        diag.ready = 1; /* submitted after the first FRAME_DONE */
        diag.ready_index = second.index;
    } else {
        check("submit-partial", result == REP_OK);
        diag.submitted++;
    }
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
    check("done-shape", event->handle == diag.canvas && event->payload_length == sizeof(done) &&
                            done.index < 2U && done.sequence == event->correlation);
    check("done-sequence", done.sequence <= diag.submitted && done.sequence > 0U);
    uint64_t now = now_us();
    if (diag.frames == 0) {
        diag.first_us = now;
    } else if (interval_count < INTERVALS) {
        intervals[interval_count++] = (uint32_t)(now - diag.last_us);
    }
    diag.last_us = now;
    diag.frames++;
    diag.present_us += done.present_us;
    if (done.present_us > diag.present_us_max) {
        diag.present_us_max = done.present_us;
    }
    diag.copy_us += done.copy_us;
    if (done.copy_us > diag.copy_us_max) {
        diag.copy_us_max = done.copy_us;
    }
    if (diag.stopped) {
        return;
    }
    pump();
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
    if (draw == (const void *)0) {
        write_report();
        return REP_OK;
    }
    check("draw-table", draw->header.service == REP_SVC_DRAW && draw->header.struct_size >= sizeof(*draw));
    check("draw-features", (diag.features & REP_DRAW_F_CANVAS) != 0);
    static_checks();
    log_line("DIAG draw ready");
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_DRAW && event->kind == REP_DRAW_EVENT_FRAME_DONE) {
        frame_done(event);
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG draw report written" : "DIAG draw report-write FAIL");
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
