/* Experiment (experiments/perf): frames whose colours tell the firmware's
 * coherence check (CONFIG_ROUNDIE_EXP_COHERENCE) where each pixel came from.
 *
 * Phase 1: whole frames, alternately red and blue; a refresh holding both is a
 * mix of two frames. Phase 2: one whole frame with a magenta lower half, then
 * only the upper half is submitted, alternately red and blue, while the rest of
 * the application's buffer is green: green on the panel is a copy outside the
 * submitted rectangle, red or blue in the lower half is stale content.
 *
 * The counts are in the firmware (RP1 BENCH <n> P); this application logs
 * "DIAG coherence done" at the end. */
#include "rep/rep4.h"
#include "rep/rep4_draw.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_DRAW, 1, 0));

#define PHASE_US 6000000U
#define RED 0xF800U
#define BLUE 0x001FU
#define GREEN 0x07E0U
#define MAGENTA 0xF81FU

static const rep_core_v1_t *core;
static const rep_draw_service_v1_t *draw;
static uint32_t instance;
static rep_handle_t canvas;
static rep_handle_t timer;
static uint32_t phase;
static uint32_t count;
static int base_sent; /* phase 2: the whole frame went */

static void fill(const rep_draw_frame_t *frame, uint32_t from, uint32_t to, uint16_t color)
{
    for (uint32_t y = from; y < to; y++) {
        uint16_t *row = (uint16_t *)(void *)((uint8_t *)frame->pixels + y * frame->stride);
        for (uint32_t x = 0; x < frame->width; x++) {
            row[x] = color;
        }
    }
}

/* One frame ahead of FRAME_DONE is enough: the previous one is presenting. */
static void pump(void)
{
    rep_draw_frame_t frame;
    frame.struct_size = sizeof(frame);
    if (phase > 1U || draw->frame_acquire(instance, canvas, &frame) != REP_OK) {
        return;
    }
    uint16_t color = (count & 1U) != 0U ? BLUE : RED;
    uint32_t half = frame.height / 2U;
    rep_draw_rect_t upper = {0, 0, (uint16_t)frame.width, (uint16_t)half};
    const rep_draw_rect_t *dirty = (const rep_draw_rect_t *)0;
    if (phase == 0U) {
        fill(&frame, 0, frame.height, color);
    } else if (!base_sent) {
        fill(&frame, 0, half, color);
        fill(&frame, half, frame.height, MAGENTA);
    } else {
        fill(&frame, 0, half, color);
        fill(&frame, half, frame.height, GREEN);
        dirty = &upper;
    }
    if (draw->frame_submit(instance, canvas, frame.index, dirty) == REP_OK) {
        count++;
        if (phase == 1U) {
            base_sent = 1;
        }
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
    const void *table = (const void *)0;
    if (core->service_get(instance, REP_SVC_DRAW, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    draw = table;
    if (draw->canvas_attach(instance, 0, REP_DRAW_FORMAT_RGB565, 2, &canvas) != REP_OK ||
        core->timer_start(instance, PHASE_US, 0, &timer) != REP_OK) {
        return REP_ERR_LIMIT;
    }
    pump();
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_DRAW && event->kind == REP_DRAW_EVENT_FRAME_DONE) {
        pump();
    } else if (event->service == REP_SVC_CORE && event->handle == timer && phase < 2U) {
        phase++;
        if (phase == 2U) {
            static const char done[] = "DIAG coherence done";
            (void)core->log(instance, REP_LOG_INFO, done, sizeof(done) - 1U);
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
