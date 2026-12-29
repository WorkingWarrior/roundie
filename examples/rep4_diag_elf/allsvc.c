/*
 * Diagnostic: every ABI 4 service of the firmware at once (docs/rep4-diag.md).
 * One view with a CANVAS widget, drawn with a package resource; audio out and
 * in at the same rate; motion, input, display, power with a keep-screen-on
 * lease; a storage write, read and remove about once a second. After RUN_US
 * the report goes to "allsvc.txt" and "DIAG allsvc report written" follows.
 * The package needs one resource (tools/hardware_validation/
 * rep4_sprite_resources.py).
 */
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_audio_in.h"
#include "rep/rep4_audio_out.h"
#include "rep/rep4_display.h"
#include "rep/rep4_draw.h"
#include "rep/rep4_input.h"
#include "rep/rep4_motion.h"
#include "rep/rep4_power.h"
#include "rep/rep4_storage.h"
#include "rep/rep4_ui.h"

REP4_MANIFEST(rep4_manifest, REP_PERMISSION_MIC,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_UI, 1, 0, REP_UI_F_WIDGETS | REP_UI_F_CANVAS, 0),
              REP4_USE(REP_SVC_DISPLAY, 1, 0),
              REP4_USE(REP_SVC_INPUT, 1, 0),
              REP4_REQUIRE(REP_SVC_DRAW, 1, 0, 0, 0),
              REP4_USE(REP_SVC_AUDIO_OUT, 1, 0),
              REP4_USE(REP_SVC_AUDIO_IN, 1, 0),
              REP4_USE(REP_SVC_MOTION, 1, 0),
              REP4_USE(REP_SVC_POWER, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#ifndef RUN_US
#define RUN_US 30000000U /* rep4_allsvc10: ten minutes (the ABI 4 campaign) */
#endif
#define TICK_US 20000U /* wanted; raised to the device's timer minimum */
#define RATE 16000U
#define VOLUME 5U /* quiet: the board sits on a desk */
#define CANVAS_W 240U
#define CANVAS_H 180U
#define REPORT_BYTES 900U
#define FAILED_NAMES 250U

static const rep_core_v1_t *core;
static const rep_ui_service_v1_t *ui;
static const rep_draw_service_v1_t *draw;
static const rep_storage_service_v1_t *storage;
static const rep_display_service_v1_t *display;
static const rep_input_service_v1_t *input;
static const rep_audio_out_service_v1_t *audio_out;
static const rep_audio_in_service_v1_t *audio_in;
static const rep_motion_service_v1_t *motion;
static const rep_power_service_v1_t *power;
static uint32_t instance;

static struct {
    uint32_t pass, fail, failed_length;
    char failed[FAILED_NAMES];
    rep_handle_t tick, deadline, view, canvas, load, resource;
    rep_handle_t display_sub, input_sub, power_sub, motion_sub, lease;
    rep_handle_t out, in, out_state, in_level;
    rep_handle_t op_write, op_read, op_remove, report_write;
    uint32_t label, canvas_widget;
    uint32_t done_reporting;
    uint32_t frames_submitted, frames_done, busy;
    uint32_t out_bytes, in_bytes, overruns, underruns;
    uint32_t motion_events, display_events, input_events, power_events, level_events, state_events;
    uint32_t label_sets, storage_cycles, allocations, errors;
    uint32_t ticks, phase, seconds;
    uint64_t next_second, started;
} diag;

static uint32_t field_tick_us;
static char report[REPORT_BYTES];
static uint32_t report_length;
static int16_t tone[512];
static uint8_t recorded[2048];
static uint8_t stored[256];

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

static const void *get(uint32_t service, const char *name)
{
    const void *table = NULL;
    check(name, core->service_get(instance, service, 1, 0, &table) == REP_OK && table != NULL);
    return table;
}

/* Draws one frame into the canvas and submits it; FRAME_DONE brings the next. */
static void pump_frame(void)
{
    if (diag.canvas == 0 || diag.done_reporting) {
        return;
    }
    rep_draw_frame_t frame;
    frame.struct_size = sizeof(frame);
    int32_t result = draw->frame_acquire(instance, diag.canvas, &frame);
    if (result != REP_OK) {
        diag.busy++;
        return;
    }
    diag.phase++;
    for (uint32_t y = 0; y < CANVAS_H; y++) {
        uint16_t *row = (uint16_t *)((uint8_t *)frame.pixels + y * frame.stride);
        uint16_t color = (uint16_t)(((y + diag.phase) & 31U) << 6);
        for (uint32_t x = 0; x < CANVAS_W; x++) {
            row[x] = color;
        }
    }
    if (diag.resource != 0) {
        int32_t x = (int32_t)(diag.phase % (CANVAS_W - 16U));
        if (draw->resource_draw(instance, diag.canvas, frame.index, diag.resource, x, 20) != REP_OK) {
            diag.errors++;
        }
    }
    rep_draw_rect_t rect = {0, 0, CANVAS_W, CANVAS_H};
    result = draw->frame_submit(instance, diag.canvas, frame.index, &rect);
    if (result == REP_OK) {
        diag.frames_submitted++;
    } else {
        diag.errors++;
    }
}

static void pump_audio(void)
{
    if (diag.out != 0) {
        for (uint32_t i = 0; i < 4U; i++) {
            int32_t written = audio_out->write(instance, diag.out, tone, sizeof(tone));
            if (written <= 0) {
                if (written < 0) {
                    diag.errors++;
                }
                break;
            }
            diag.out_bytes += (uint32_t)written;
        }
    }
    if (diag.in != 0) {
        for (uint32_t i = 0; i < 4U; i++) {
            int32_t got = audio_in->read(instance, diag.in, recorded, sizeof(recorded));
            if (got <= 0) {
                if (got < 0) {
                    diag.errors++;
                }
                break;
            }
            diag.in_bytes += (uint32_t)got;
        }
    }
}

/* Once a second: a new label text, a storage cycle, an allocation. */
static void second(void)
{
    static const char label[] = "all services";
    if (ui->set_text(instance, diag.label, label, sizeof(label) - 1U) == REP_OK) {
        diag.label_sets++;
    }
    if (diag.op_write == 0 && diag.op_read == 0 && diag.op_remove == 0) {
        if (storage->write(instance, "all.bin", stored, sizeof(stored), &diag.op_write) != REP_OK) {
            diag.errors++;
        }
    }
    void *block = NULL;
    if (core->alloc(instance, 1024, &block) /* heap quota: 4 KiB */ == REP_OK) {
        diag.allocations++;
        if (core->release(instance, block) != REP_OK) {
            diag.errors++;
        }
    } else {
        diag.errors++;
    }
    /* The lease is granted for 2 minutes at a time, 10 at most. */
    if (power != NULL && diag.lease != 0 && ++diag.seconds % 60U == 0U) {
        int32_t renewed = power->renew_lease(instance, diag.lease);
        if (renewed != REP_OK && now_us() - diag.started < 590000000ULL) {
            diag.errors++;
        }
    }
    if (power != NULL) {
        rep_power_battery_t battery;
        battery.struct_size = sizeof(battery);
        if (power->battery(instance, &battery) != REP_OK) {
            diag.errors++;
        }
    }
}

static void write_report(void)
{
    if (diag.done_reporting) {
        return;
    }
    diag.done_reporting = 1;
    if (diag.out != 0) {
        rep_audio_out_state_t state;
        state.struct_size = sizeof(state);
        if (audio_out->state(instance, diag.out, &state) == REP_OK) {
            diag.underruns = state.underruns;
        }
        (void)core->handle_close(instance, diag.out);
        diag.out = 0;
    }
    if (diag.in != 0) {
        rep_audio_in_state_t state;
        state.struct_size = sizeof(state);
        if (audio_in->state(instance, diag.in, &state) == REP_OK) {
            diag.overruns = state.overruns;
        }
        (void)core->handle_close(instance, diag.in);
        diag.in = 0;
    }
    check("frames", diag.frames_done > 100U);
    check("audio-out", diag.out_bytes > RATE); /* over half a second of mono PCM */
    check("audio-in", diag.in_bytes > RATE);
    check("motion", diag.motion_events > 10U);
    check("display", diag.display_events > 0U);
    check("storage", diag.storage_cycles > 5U);
    check("errors", diag.errors == 0U);
    report_length = 0;
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("elapsed_ms", (int64_t)((now_us() - diag.started) / 1000U));
    field("frames", diag.frames_done);
    field("frame_busy", diag.busy);
    field("audio_out_bytes", diag.out_bytes);
    field("audio_out_underruns", diag.underruns);
    field("audio_in_bytes", diag.in_bytes);
    field("audio_in_overruns", diag.overruns);
    field("level_events", diag.level_events);
    field("out_state_events", diag.state_events);
    field("motion_events", diag.motion_events);
    field("display_events", diag.display_events);
    field("input_events", diag.input_events);
    field("power_events", diag.power_events);
    field("label_sets", diag.label_sets);
    field("storage_cycles", diag.storage_cycles);
    field("allocations", diag.allocations);
    field("ticks", diag.ticks);
    field("tick_us", field_tick_us);
    field("errors", diag.errors);
    /* Services with a number but no table in this firmware: their state. */
    for (uint32_t service = REP_SVC_TIME; service <= REP_SVC_MEDIA; service++) {
        if (service == REP_SVC_STORAGE) {
            continue;
        }
        rep_service_info_t info;
        info.struct_size = sizeof(info);
        int32_t result = core->service_info(instance, service, &info);
        text(report, sizeof(report), &report_length, "svc");
        number(report, sizeof(report), &report_length, service);
        field("", result == REP_OK ? info.state : result);
    }
    field("done", 1);
    if (storage->write(instance, "allsvc.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG allsvc report-write FAIL");
    }
}

static int32_t init(const rep_context_v4_t *context)
{
    instance = context->instance;
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    storage = get(REP_SVC_STORAGE, "storage-get");
    ui = get(REP_SVC_UI, "ui-get");
    draw = get(REP_SVC_DRAW, "draw-get");
    display = get(REP_SVC_DISPLAY, "display-get");
    input = get(REP_SVC_INPUT, "input-get");
    audio_out = get(REP_SVC_AUDIO_OUT, "audio-out-get");
    audio_in = get(REP_SVC_AUDIO_IN, "audio-in-get");
    motion = get(REP_SVC_MOTION, "motion-get");
    power = get(REP_SVC_POWER, "power-get");
    if (storage == NULL || ui == NULL || draw == NULL) {
        return REP_ERR_UNAVAILABLE;
    }
    diag.started = now_us();
    diag.next_second = diag.started;
    for (uint32_t i = 0; i < 512U; i++) {
        tone[i] = (int16_t)(((i / 16U) & 1U) != 0 ? 600 : -600); /* 500 Hz */
    }
    rep_limits_t limits;
    limits.struct_size = sizeof(limits);
    check("limits", core->limits(instance, &limits) == REP_OK);
    uint32_t tick_us = limits.timer_min_period_us > TICK_US ? limits.timer_min_period_us : TICK_US;
    field_tick_us = tick_us;
    check("tick", core->timer_start(instance, tick_us, 0, &diag.tick) == REP_OK);
    check("deadline", core->timer_start(instance, RUN_US, REP_TIMER_F_ONE_SHOT, &diag.deadline) == REP_OK);

    check("view", ui->view_open(instance, 0, &diag.view) == REP_OK);
    rep_ui_spec_t spec = {0};
    spec.struct_size = sizeof(spec);
    spec.type = REP_UI_TYPE_LABEL;
    spec.x = 80;
    spec.y = 40;
    spec.width = 200;
    spec.height = 30;
    check("label", ui->create(instance, diag.view, &spec, &diag.label) == REP_OK);
    spec.type = REP_UI_TYPE_CANVAS;
    spec.x = 60;
    spec.y = 90;
    spec.width = CANVAS_W;
    spec.height = CANVAS_H;
    check("canvas-widget", ui->create(instance, diag.view, &spec, &diag.canvas_widget) == REP_OK);
    check("canvas-attach", draw->canvas_attach(instance, diag.canvas_widget, REP_DRAW_FORMAT_RGB565, 2,
                                               &diag.canvas) == REP_OK);
    check("resource-load", draw->resource_load(instance, 0, &diag.load) == REP_OK);

    if (display != NULL) {
        check("display-sub", display->subscribe(instance, REP_DISPLAY_TOPIC_STATE, 0, &diag.display_sub) == REP_OK);
    }
    if (input != NULL) {
        check("input-sub", input->subscribe(instance, 0, &diag.input_sub) == REP_OK);
    }
    if (power != NULL) {
        check("power-sub", power->subscribe(instance, REP_POWER_TOPIC_BATTERY, 0, &diag.power_sub) == REP_OK);
        check("lease", power->acquire_lease(instance, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &diag.lease) == REP_OK);
    }
    if (motion != NULL) {
        check("motion-sub", motion->subscribe(instance, REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO, 20000,
                                              &diag.motion_sub) == REP_OK);
    }
    if (audio_out != NULL) {
        check("audio-out-open", audio_out->open(instance, RATE, 1, VOLUME, &diag.out) == REP_OK);
        check("audio-out-sub", audio_out->subscribe(instance, REP_AUDIO_OUT_TOPIC_STATE, 0, &diag.out_state) == REP_OK);
    }
    if (audio_in != NULL) {
        check("audio-in-open", audio_in->open(instance, RATE, 1, 0, &diag.in) == REP_OK);
        check("audio-in-sub", audio_in->subscribe(instance, REP_AUDIO_IN_TOPIC_LEVEL, 0, &diag.in_level) == REP_OK);
    }
    pump_frame();
    log_line("DIAG allsvc ready");
    return REP_OK;
}

static void completed(const rep_event_v4_t *event)
{
    if (event->handle == diag.load && diag.load != 0) {
        check("resource-loaded", event->status == REP_OK);
        if (event->status == REP_OK) {
            diag.resource = diag.load;
        }
        diag.load = 0;
    } else if (event->handle == diag.op_write && diag.op_write != 0) {
        check("write", event->status == REP_OK);
        (void)core->handle_close(instance, diag.op_write);
        diag.op_write = 0;
        if (!diag.done_reporting &&
            storage->read(instance, "all.bin", 0, sizeof(stored), &diag.op_read) != REP_OK) {
            diag.errors++;
        }
    } else if (event->handle == diag.op_read && diag.op_read != 0) {
        check("read", event->status == REP_OK);
        (void)core->handle_close(instance, diag.op_read);
        diag.op_read = 0;
        if (!diag.done_reporting && storage->remove(instance, "all.bin", &diag.op_remove) != REP_OK) {
            diag.errors++;
        }
    } else if (event->handle == diag.op_remove && diag.op_remove != 0) {
        check("remove", event->status == REP_OK);
        (void)core->handle_close(instance, diag.op_remove);
        diag.op_remove = 0;
        diag.storage_cycles++;
    } else if (event->handle == diag.report_write && diag.report_write != 0) {
        (void)core->handle_close(instance, diag.report_write);
        diag.report_write = 0;
        log_line(event->status == REP_OK ? "DIAG allsvc report written" : "DIAG allsvc report-write FAIL");
    } else if (event->handle == diag.lease && now_us() - diag.started >= 590000000ULL) {
        diag.lease = 0; /* the lease cap, at the end of the long run */
    } else if (!diag.done_reporting) {
        diag.errors++; /* a session or lease ended under us */
        check("unexpected-end", 0);
    }
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    instance = context->instance;
    if (event->kind == REP_EVENT_COMPLETED) {
        completed(event);
    } else if (event->handle == diag.deadline) {
        write_report();
    } else if (event->handle == diag.tick) {
        diag.ticks++;
        if (!diag.done_reporting) {
            pump_audio();
            if (now_us() >= diag.next_second) {
                diag.next_second += 1000000U;
                second();
            }
            if (diag.frames_submitted == diag.frames_done) {
                pump_frame();
            }
        }
    } else if (event->handle == diag.canvas) {
        diag.frames_done++;
        pump_frame();
    } else if (event->handle == diag.motion_sub) {
        diag.motion_events++;
    } else if (event->handle == diag.display_sub) {
        diag.display_events++;
    } else if (event->handle == diag.input_sub) {
        diag.input_events++;
    } else if (event->handle == diag.power_sub) {
        diag.power_events++;
    } else if (event->handle == diag.in_level) {
        diag.level_events++;
    } else if (event->handle == diag.out_state) {
        diag.state_events++;
    }
    return REP_OK;
}

static int32_t lifecycle(const rep_context_v4_t *context)
{
    instance = context->instance;
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    .abi = REP4_ABI,
    .struct_size = sizeof(descriptor),
    .init = init,
    .start = start,
    .on_event = on_event,
    .suspend = lifecycle,
    .resume = lifecycle,
    .stop = lifecycle,
    .destroy = lifecycle,
};

const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    core = table;
    return &descriptor;
}
