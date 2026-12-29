/* ABI 4 draw service v1 (docs/device-services.md section 12.5): the canvas.
 *
 * Frames are lent system buffers (section 10.1 rule 4) in PSRAM, allocated at
 * the instance's first canvas_attach and freed when the instance ended (the
 * ended hook), so a late application write can never reach freed memory. The
 * GUI task copies a submitted rectangle under a hold (section 8.4 step 6):
 * unload waits for that copy before the instance's last code runs. */
#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "draw4_state.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "manager_private.h"
#include "rep4_struct.h"
#include "roundie_elf.h"
#include "roundie_elf_draw.h"

#define CANVAS_TOPIC 1U
#define UI_VIEW_TOPIC 1U /* ui4.c VIEW_TOPIC */

static roundie_lock_t draw_lock = ROUNDIE_LOCK_INITIALIZER;
static rep4_draw_t draw;
/* Frames of the current instance: allocated and freed by the executor,
 * assigned under draw_lock (the GUI reads them in take). */
static uint8_t *frame_memory[REP4_DRAW_FRAMES_MAX];
/* Allocated but not zeroed yet: the first acquire zeroes it, so attach does
 * not pay for every frame in one callback (a frame is about 8 ms of PSRAM
 * writes on the 1.85B). */
static bool frame_blank[REP4_DRAW_FRAMES_MAX];
static uint32_t frame_instance;
static void (*_Atomic gui_wake)(void);

/* ---- Resources (resource_load): one slot a load, executor to worker ----
 *
 * A slot is QUEUED by resource_load (executor), RUNNING while the storage
 * worker reads it, DONE once it holds a verified copy in PSRAM. A DONE slot
 * belongs to the operation's handle: only the executor frees it (released
 * when the handle closes or the instance stops; ended as a backstop), so
 * resource_draw reads its data without the lock. A load that did not finish
 * REP_OK is freed by the worker at once. */
#define RESOURCE_PATH_MAX 96U
#define RESOURCE_SLOTS 8U
#define RESOURCE_BYTES_MAX (192U * 1024U) /* PSRAM an instance's resources may hold */

typedef enum {
    SLOT_FREE,
    SLOT_QUEUED,
    SLOT_RUNNING,
    SLOT_DONE,
} slot_state_t;

typedef struct {
    uint8_t state;
    uint32_t token;
    uint32_t serial;
    uint32_t index;
    rep4_draw_image_t image;
    uint8_t *memory;
    uint32_t bytes;
} resource_slot_t;

static roundie_elf_resource_reader_t _Atomic resource_reader;
static resource_slot_t slots[RESOURCE_SLOTS];
static uint32_t slot_serial;
static uint32_t resource_bytes; /* held by DONE and RUNNING slots */
/* The running package's resource section (bound before it starts). */
static char bound_path[RESOURCE_PATH_MAX];
static uint32_t bound_offset;
static uint32_t bound_length;

void roundie_elf_draw4_set_gui_wake(void (*wake)(void))
{
    atomic_store(&gui_wake, wake);
}

/* Under draw_lock: whether the granted canvas is still open. */
static bool canvas_open(void)
{
    return roundie_elf_sub_count(REP_SVC_DRAW, CANVAS_TOPIC) != 0;
}

bool roundie_elf_draw4_covers_view(void)
{
    roundie_lock(&draw_lock);
    bool covers = draw.held && draw.widget == 0 && canvas_open();
    roundie_unlock(&draw_lock);
    return covers;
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
    out->widget = submit.widget;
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
        frame_blank[i] = false;
    }
    frame_instance = 0;
    /* Every handle is closed by now; a DONE slot left is freed here. A
     * RUNNING one is the worker's: its finish fails and it frees it. */
    uint8_t *resources[RESOURCE_SLOTS];
    for (uint32_t i = 0; i < RESOURCE_SLOTS; i++) {
        resources[i] = NULL;
        if (slots[i].state == SLOT_DONE || slots[i].state == SLOT_QUEUED) {
            resources[i] = slots[i].memory;
            resource_bytes -= slots[i].bytes;
            memset(&slots[i], 0, sizeof(slots[i]));
        }
    }
    bound_path[0] = '\0';
    bound_offset = 0;
    bound_length = 0;
    roundie_unlock(&draw_lock);
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        heap_caps_free(freed[i]);
    }
    for (uint32_t i = 0; i < RESOURCE_SLOTS; i++) {
        heap_caps_free(resources[i]);
    }
}

/* Executor, outside the runtime lock: a resource_load handle is gone. */
static void draw4_released(uint32_t token)
{
    uint8_t *memory = NULL;
    roundie_lock(&draw_lock);
    for (uint32_t i = 0; i < RESOURCE_SLOTS; i++) {
        if (slots[i].state == SLOT_DONE && slots[i].token == token) {
            memory = slots[i].memory;
            resource_bytes -= slots[i].bytes;
            memset(&slots[i], 0, sizeof(slots[i]));
        }
    }
    roundie_unlock(&draw_lock);
    heap_caps_free(memory);
}

static const roundie_elf_service_ops_t draw4_ops = {draw4_stopped, draw4_suspended, draw4_resumed,
                                                     draw4_released, draw4_ended};

void roundie_elf_draw4_configure(uint16_t width, uint16_t height)
{
    if (width == 0 || height == 0) {
        return;
    }
    rep4_draw_t configured;
    rep4_draw_configure(&configured, width, height, CONFIG_ROUNDIE_REP4_FRAME_QUOTA_BYTES);
    uint32_t features = REP_DRAW_F_CANVAS;
    if (atomic_load(&resource_reader) != NULL) {
        features |= REP_DRAW_F_RESOURCES;
    }
    if (roundie_elf_service_add(REP_SVC_DRAW, 0, features, &roundie_elf_draw4_table, &draw4_ops)) {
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

/* Executor (the caller's callback): the first `count` frames of the
 * instance; frames from an earlier canvas of the instance are kept. Only
 * frames in use are allocated, so the frame quota counts real memory. A new
 * frame is zeroed by its first acquire. */
static bool frames_allocate(uint32_t instance, uint32_t bytes, uint32_t count)
{
    uint8_t *held[REP4_DRAW_FRAMES_MAX];
    roundie_lock(&draw_lock);
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        held[i] = frame_instance == instance ? frame_memory[i] : NULL;
    }
    roundie_unlock(&draw_lock);
    uint8_t *added[REP4_DRAW_FRAMES_MAX] = {NULL};
    for (uint32_t i = 0; i < count; i++) {
        if (held[i] != NULL) {
            continue;
        }
        /* 64: GDMA bursts and cache lines (the launcher copies whole rows by GDMA). */
        added[i] = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (added[i] == NULL) {
            for (uint32_t j = 0; j < i; j++) {
                heap_caps_free(added[j]);
            }
            return false;
        }
    }
    roundie_lock(&draw_lock);
    for (uint32_t i = 0; i < count; i++) {
        if (added[i] != NULL) {
            frame_memory[i] = added[i];
            frame_blank[i] = true;
        }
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
    uint16_t width = 0;
    uint16_t height = 0;
    if (widget == 0) {
        if (roundie_elf_sub_count(REP_SVC_UI, UI_VIEW_TOPIC) != 0) {
            return REP_ERR_BUSY; /* the whole view is the ui view's; draw into a CANVAS widget */
        }
    } else {
        result = roundie_elf_ui4_canvas(instance, widget, &width, &height);
        if (result != REP_OK) {
            return result;
        }
    }
    if (!frames_allocate(instance, bytes, frames)) {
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
        if (widget != 0) {
            rep4_draw_area(&draw, widget, width, height);
        }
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
        frame.width = draw.width;
        frame.height = draw.height;
        frame.pixels = frame_memory[index];
    }
    bool blank = result == REP_OK && frame_blank[index];
    if (blank) {
        frame_blank[index] = false;
    }
    uint32_t bytes = draw.info.frame_bytes;
    roundie_unlock(&draw_lock);
    if (result != REP_OK) {
        return result;
    }
    if (blank) {
        /* Acquired: only this caller uses the frame until it submits it. */
        memset(frame.pixels, 0, bytes);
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

void roundie_elf_draw4_set_resource_reader(roundie_elf_resource_reader_t reader)
{
    atomic_store(&resource_reader, reader);
}

void roundie_elf_draw4_bind_resources(const char *path, uint32_t offset, uint32_t length)
{
    roundie_lock(&draw_lock);
    bound_path[0] = '\0';
    bound_offset = 0;
    bound_length = 0;
    if (path != NULL && length != 0 && strlen(path) < sizeof(bound_path)) {
        memcpy(bound_path, path, strlen(path) + 1U);
        bound_offset = offset;
        bound_length = length;
    }
    roundie_unlock(&draw_lock);
}

static int32_t draw_resource_load(uint32_t instance, uint32_t index, rep_handle_t *out_operation)
{
    if (!roundie_elf_app_range(instance, out_operation, sizeof(*out_operation), true) ||
        ((uintptr_t)out_operation & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out_operation = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    if (atomic_load(&resource_reader) == NULL) {
        return REP_ERR_UNSUPPORTED;
    }
    resource_slot_t *slot = NULL;
    roundie_lock(&draw_lock);
    if (bound_length == 0) {
        result = REP_ERR_INVALID; /* the package has no resources */
    } else {
        result = REP_ERR_BUSY;
        for (uint32_t i = 0; i < RESOURCE_SLOTS; i++) {
            if (slots[i].state == SLOT_FREE) {
                slot = &slots[i];
                memset(slot, 0, sizeof(*slot));
                slot->state = SLOT_QUEUED; /* reserved; token 0 until submitted */
                break;
            }
        }
    }
    roundie_unlock(&draw_lock);
    if (slot == NULL) {
        return result;
    }
    uint32_t handle = 0;
    uint32_t token = 0;
    result = roundie_elf_op_submit(instance, REP_SVC_DRAW, &handle, &token);
    roundie_lock(&draw_lock);
    if (result == REP_OK) {
        slot->token = token;
        slot->serial = ++slot_serial;
        slot->index = index;
    } else {
        memset(slot, 0, sizeof(*slot));
    }
    roundie_unlock(&draw_lock);
    if (result != REP_OK) {
        return result;
    }
    roundie_elf_worker_wake();
    *out_operation = handle;
    return REP_OK;
}

static void *resource_allocate(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void resource_free(void *memory)
{
    heap_caps_free(memory);
}

bool roundie_elf_draw4_poll(void)
{
    resource_slot_t *slot = NULL;
    char path[RESOURCE_PATH_MAX];
    uint32_t offset = 0;
    uint32_t length = 0;
    roundie_lock(&draw_lock);
    for (uint32_t i = 0; i < RESOURCE_SLOTS; i++) {
        if (slots[i].state == SLOT_QUEUED && slots[i].token != 0 &&
            (slot == NULL || slots[i].serial < slot->serial)) {
            slot = &slots[i];
        }
    }
    if (slot != NULL) {
        slot->state = SLOT_RUNNING;
        memcpy(path, bound_path, sizeof(path));
        offset = bound_offset;
        length = bound_length;
    }
    roundie_unlock(&draw_lock);
    if (slot == NULL) {
        return false;
    }
    roundie_elf_resource_reader_t reader = atomic_load(&resource_reader);
    rep_draw_resource_t completion;
    memset(&completion, 0, sizeof(completion));
    roundie_elf_resource_t loaded;
    memset(&loaded, 0, sizeof(loaded));
    bool detached = false;
    int32_t result = roundie_elf_op_begin(slot->token, &detached);
    if (result == REP_OK && detached) {
        result = REP_ERR_STOPPING; /* nobody can draw it */
    } else if (result == REP_OK && (reader == NULL || path[0] == '\0')) {
        result = REP_ERR_UNAVAILABLE; /* the instance ended before it ran */
    } else if (result == REP_OK) {
        result = reader(path, offset, length, slot->index, resource_allocate, resource_free, &loaded);
    } else if (result != REP_ERR_CANCELLED) {
        result = REP_ERR_STOPPING;
    }
    uint32_t token = slot->token;
    uint32_t resource_index = slot->index;
    roundie_lock(&draw_lock);
    if (result == REP_OK) {
        if (resource_bytes + loaded.length > RESOURCE_BYTES_MAX) {
            result = REP_ERR_LIMIT;
        } else {
            resource_bytes += loaded.length;
            slot->memory = loaded.data;
            slot->bytes = loaded.length;
            slot->image.format = loaded.format;
            slot->image.palette_count = loaded.palette_count;
            slot->image.width = loaded.width;
            slot->image.height = loaded.height;
            slot->image.data = loaded.data;
            slot->state = SLOT_DONE; /* before op_finish publishes it */
            loaded.data = NULL;
        }
    }
    roundie_unlock(&draw_lock);
    resource_free(loaded.data);
    if (result == REP_OK) {
        completion.width = slot->image.width;
        completion.height = slot->image.height;
        completion.palette_count = slot->image.palette_count;
        completion.format = slot->image.format;
        completion.bytes = slot->bytes;
    }
    int32_t finished = roundie_elf_op_finish(token, result, 0, &completion, sizeof(completion));
    uint8_t *memory = NULL;
    roundie_lock(&draw_lock);
    /* Not published: nobody draws it or releases it. A DONE slot still
     * holding this token has not been released. */
    bool owned = result != REP_OK || (finished != REP_OK && slot->state == SLOT_DONE && slot->token == token);
    if (owned) {
        memory = slot->memory;
        resource_bytes -= slot->bytes;
        memset(slot, 0, sizeof(*slot));
    }
    roundie_unlock(&draw_lock);
    heap_caps_free(memory);
    if (result != REP_OK && result != REP_ERR_STOPPING) {
        ESP_LOGW("draw4", "resource %" PRIu32 " refused: %" PRId32, resource_index, result);
    }
    roundie_lock(&draw_lock);
    bool more = false;
    for (uint32_t i = 0; i < RESOURCE_SLOTS; i++) {
        if (slots[i].state == SLOT_QUEUED && slots[i].token != 0) {
            more = true;
        }
    }
    roundie_unlock(&draw_lock);
    return more;
}

static int32_t draw_resource_draw(uint32_t instance, rep_handle_t canvas, uint32_t index, rep_handle_t resource,
                                  int32_t x, int32_t y)
{
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    uint32_t token = 0;
    bool finished = false;
    result = roundie_elf_op_find(instance, REP_SVC_DRAW, resource, &token, &finished);
    if (result != REP_OK) {
        return REP_ERR_STALE;
    }
    if (!finished) {
        return REP_ERR_BUSY;
    }
    rep4_draw_image_t image;
    uint16_t *pixels = NULL;
    uint32_t stride = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    roundie_lock(&draw_lock);
    result = canvas_check(instance, canvas);
    if (result == REP_OK && (index >= draw.frames || draw.state[index] != REP4_FRAME_ACQUIRED)) {
        result = REP_ERR_INVALID;
    }
    if (result == REP_OK) {
        result = REP_ERR_STALE;
        for (uint32_t i = 0; i < RESOURCE_SLOTS; i++) {
            if (slots[i].state == SLOT_DONE && slots[i].token == token) {
                image = slots[i].image;
                result = REP_OK;
            }
        }
    }
    if (result == REP_OK) {
        pixels = (uint16_t *)frame_memory[index];
        stride = draw.info.stride;
        width = draw.width; /* clipped to the canvas's area */
        height = draw.height;
    }
    roundie_unlock(&draw_lock);
    if (result != REP_OK) {
        return result;
    }
    /* The executor: the frame stays ACQUIRED and the slot DONE meanwhile
     * (only this task submits the one or releases the other). */
    rep4_draw_blit(pixels, stride, width, height, x, y, &image);
    return REP_OK;
}

const rep_draw_service_v1_t roundie_elf_draw4_table = {
    {REP_SVC_DRAW, 1, 0, sizeof(rep_draw_service_v1_t), 0},
    draw_describe,
    draw_attach,
    draw_acquire,
    draw_submit,
    draw_resource_load,
    draw_resource_draw,
};
