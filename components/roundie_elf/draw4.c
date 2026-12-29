/* ABI 4 draw service v1 (docs/device-services.md section 12.5): the canvas.
 *
 * Frames are lent system buffers (section 10.1 rule 4) in PSRAM, allocated at
 * the instance's first canvas_attach and freed when the instance ended (the
 * ended hook), so a late application write can never reach freed memory. The
 * GUI task copies a submitted rectangle under a hold (section 8.4 step 6):
 * unload waits for that copy before the instance's last code runs. */
#include <stdatomic.h>
#include <string.h>
#include "draw4_state.h"
#include "esp_heap_caps.h"
#include "manager_private.h"
#include "rep4_struct.h"
#include "roundie_elf.h"
#include "roundie_elf_draw.h"

#define CANVAS_TOPIC 1U

static roundie_lock_t draw_lock = ROUNDIE_LOCK_INITIALIZER;
static rep4_draw_t draw;
/* Frames of the current instance: allocated and freed by the executor,
 * assigned under draw_lock (the GUI reads them in take). */
static uint8_t *frame_memory[REP4_DRAW_FRAMES_MAX];
static uint32_t frame_instance;
static void (*_Atomic gui_wake)(void);

void roundie_elf_draw4_set_gui_wake(void (*wake)(void))
{
    atomic_store(&gui_wake, wake);
}

/* Under draw_lock: whether the granted canvas is still open. */
static bool canvas_open(void)
{
    return roundie_elf_sub_count(REP_SVC_DRAW, CANVAS_TOPIC) != 0;
}

bool roundie_elf_draw4_take(roundie_elf_draw_frame_t *out)
{
    rep4_draw_submit_t submit;
    roundie_lock(&draw_lock);
    bool taken = rep4_draw_take(&draw, &submit);
    uint8_t *pixels = taken ? frame_memory[submit.index] : NULL;
    uint32_t stride = draw.info.stride;
    roundie_unlock(&draw_lock);
    if (!taken) {
        return false;
    }
    /* Refused once the instance stops: the frame may be about to be freed. */
    if (pixels == NULL || !roundie_elf_hold_acquire(submit.instance)) {
        rep_event_v4_t unused;
        roundie_lock(&draw_lock);
        (void)rep4_draw_presented(&draw, submit.sequence, 0, (uint64_t)roundie_time_us(), &unused);
        roundie_unlock(&draw_lock);
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->instance = submit.instance;
    out->sequence = submit.sequence;
    out->pixels = pixels;
    out->stride = stride;
    out->x = submit.rect.x;
    out->y = submit.rect.y;
    out->width = submit.rect.width;
    out->height = submit.rect.height;
    return true;
}

void roundie_elf_draw4_done(const roundie_elf_draw_frame_t *frame, uint32_t copy_us)
{
    rep_event_v4_t event;
    roundie_lock(&draw_lock);
    bool built = rep4_draw_presented(&draw, frame->sequence, copy_us, (uint64_t)roundie_time_us(), &event);
    rep_handle_t handle = draw.handle;
    bool wake = built && canvas_open() && roundie_elf_sub_post_handle_deferred(handle, &event);
    roundie_unlock(&draw_lock);
    roundie_elf_hold_release(frame->instance);
    if (wake) {
        roundie_elf_wake();
    }
}

/* Executor, when the instance stops (before its stop callback). */
static void draw4_stopped(void)
{
    roundie_lock(&draw_lock);
    rep4_draw_release(&draw);
    roundie_unlock(&draw_lock);
}

static void draw4_suspended(void)
{
    roundie_lock(&draw_lock);
    rep4_draw_pause(&draw, true);
    roundie_unlock(&draw_lock);
}

static void draw4_resumed(void)
{
    roundie_lock(&draw_lock);
    rep4_draw_pause(&draw, false);
    roundie_unlock(&draw_lock);
}

/* Executor, after the instance's last code and every hold. */
static void draw4_ended(void)
{
    roundie_lock(&draw_lock);
    rep4_draw_release(&draw);
    draw.pending = false;
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        draw.state[i] = REP4_FRAME_FREE;
    }
    uint8_t *freed[REP4_DRAW_FRAMES_MAX];
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        freed[i] = frame_memory[i];
        frame_memory[i] = NULL;
    }
    frame_instance = 0;
    roundie_unlock(&draw_lock);
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        heap_caps_free(freed[i]);
    }
}

static const roundie_elf_service_ops_t draw4_ops = {draw4_stopped, draw4_suspended, draw4_resumed, NULL,
                                                     draw4_ended};

void roundie_elf_draw4_configure(uint16_t width, uint16_t height)
{
    if (width == 0 || height == 0) {
        return;
    }
    rep4_draw_t configured;
    rep4_draw_configure(&configured, width, height);
    if (roundie_elf_service_add(REP_SVC_DRAW, 0, REP_DRAW_F_CANVAS, &roundie_elf_draw4_table, &draw4_ops)) {
        roundie_lock(&draw_lock);
        draw = configured;
        roundie_unlock(&draw_lock);
    }
}

static int32_t draw_describe(uint32_t instance, rep_draw_info_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    roundie_lock(&draw_lock);
    rep_draw_info_t info = draw.info;
    roundie_unlock(&draw_lock);
    int32_t written = rep4_struct_write(out, sizeof(info), &info, sizeof(info));
    return written < 0 ? written : REP_OK;
}

/* Executor (the caller's callback): both frames of the instance, once. */
static bool frames_allocate(uint32_t instance, uint32_t bytes)
{
    roundie_lock(&draw_lock);
    bool allocated = frame_instance == instance && frame_memory[0] != NULL;
    roundie_unlock(&draw_lock);
    if (allocated) {
        return true;
    }
    uint8_t *frames[REP4_DRAW_FRAMES_MAX];
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        frames[i] = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (frames[i] == NULL) {
            for (uint32_t j = 0; j < i; j++) {
                heap_caps_free(frames[j]);
            }
            return false;
        }
        memset(frames[i], 0, bytes);
    }
    roundie_lock(&draw_lock);
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        frame_memory[i] = frames[i];
    }
    frame_instance = instance;
    roundie_unlock(&draw_lock);
    return true;
}

static int32_t draw_attach(uint32_t instance, uint32_t widget, uint32_t format, uint32_t frames, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    roundie_lock(&draw_lock);
    result = rep4_draw_admit(&draw, widget, format, frames, canvas_open());
    uint32_t bytes = draw.info.frame_bytes;
    roundie_unlock(&draw_lock);
    if (result != REP_OK) {
        return result;
    }
    if (!frames_allocate(instance, bytes)) {
        return REP_ERR_NO_MEMORY;
    }
    rep_handle_t handle = 0;
    roundie_lock(&draw_lock);
    result = rep4_draw_admit(&draw, widget, format, frames, canvas_open());
    if (result == REP_OK) {
        result = roundie_elf_sub_open(instance, REP_SVC_DRAW, CANVAS_TOPIC, &handle);
    }
    if (result == REP_OK) {
        rep4_draw_hold(&draw, instance, handle, frames);
    }
    roundie_unlock(&draw_lock);
    *out = handle;
    return result;
}

/* Under draw_lock: the caller's open canvas `canvas`. */
static int32_t canvas_check(uint32_t instance, rep_handle_t canvas)
{
    if (!draw.held || draw.instance != instance || draw.handle != canvas || canvas == 0) {
        return REP_ERR_STALE;
    }
    if (!canvas_open()) {
        rep4_draw_release(&draw);
        return REP_ERR_STALE;
    }
    return REP_OK;
}

static int32_t draw_acquire(uint32_t instance, rep_handle_t canvas, rep_draw_frame_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    rep_draw_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.struct_size = sizeof(frame);
    roundie_lock(&draw_lock);
    result = canvas_check(instance, canvas);
    uint32_t index = 0;
    if (result == REP_OK) {
        result = rep4_draw_acquire(&draw, &index);
    }
    if (result == REP_OK) {
        frame.index = index;
        frame.stride = draw.info.stride;
        frame.format = REP_DRAW_FORMAT_RGB565;
        frame.width = draw.info.width;
        frame.height = draw.info.height;
        frame.pixels = frame_memory[index];
    }
    roundie_unlock(&draw_lock);
    if (result != REP_OK) {
        return result;
    }
    int32_t written = rep4_struct_write(out, sizeof(frame), &frame, sizeof(frame));
    return written < 0 ? written : REP_OK;
}

static int32_t draw_submit(uint32_t instance, rep_handle_t canvas, uint32_t index, const rep_draw_rect_t *dirty)
{
    rep_draw_rect_t rect;
    if (dirty != NULL) {
        if (!roundie_elf_app_range(instance, dirty, sizeof(*dirty), false) || ((uintptr_t)dirty & 1U) != 0) {
            return REP_ERR_INVALID;
        }
        rect = *dirty;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    roundie_lock(&draw_lock);
    result = canvas_check(instance, canvas);
    if (result == REP_OK) {
        result = rep4_draw_submit(&draw, index, dirty != NULL ? &rect : NULL, (uint64_t)roundie_time_us());
    }
    roundie_unlock(&draw_lock);
    if (result == REP_OK) {
        void (*wake)(void) = atomic_load(&gui_wake);
        if (wake != NULL) {
            wake();
        }
    }
    return result;
}

const rep_draw_service_v1_t roundie_elf_draw4_table = {
    {REP_SVC_DRAW, 1, 0, sizeof(rep_draw_service_v1_t), 0},
    draw_describe,
    draw_attach,
    draw_acquire,
    draw_submit,
};
