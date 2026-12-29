/* Pure state of the ABI 4 draw service (draw4_state.h). */
#include <string.h>
#include "draw4_state.h"

void rep4_draw_configure(rep4_draw_t *draw, uint16_t width, uint16_t height, uint32_t frame_quota)
{
    memset(draw, 0, sizeof(*draw));
    draw->info.struct_size = sizeof(draw->info);
    draw->info.width = width;
    draw->info.height = height;
    draw->info.frames_max = REP4_DRAW_FRAMES_MAX;
    draw->info.formats = REP_DRAW_FORMAT_RGB565;
    draw->info.stride = (uint32_t)width * 2U;
    draw->info.frame_bytes = draw->info.stride * height;
    draw->info.alignment = 4;
    draw->frame_quota = frame_quota;
}

int32_t rep4_draw_admit(rep4_draw_t *draw, uint32_t widget, uint32_t format, uint32_t frames, bool open)
{
    if (draw->info.width == 0) {
        return REP_ERR_UNSUPPORTED;
    }
    (void)widget; /* the service checks it against ui (draw4.c) */
    if (format != REP_DRAW_FORMAT_RGB565 || frames == 0 || frames > draw->info.frames_max) {
        return REP_ERR_INVALID;
    }
    if ((uint64_t)frames * draw->info.frame_bytes > draw->frame_quota) {
        return REP_ERR_LIMIT;
    }
    if (draw->held && open) {
        return REP_ERR_BUSY;
    }
    if (draw->held) {
        rep4_draw_release(draw);
    }
    return REP_OK;
}

void rep4_draw_hold(rep4_draw_t *draw, uint32_t instance, rep_handle_t handle, uint32_t frames)
{
    draw->held = true;
    draw->instance = instance;
    draw->handle = handle;
    draw->frames = frames;
    draw->sequence = 0; /* each canvas numbers its submits from 1 */
    draw->widget = 0;
    draw->width = draw->info.width;
    draw->height = draw->info.height;
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        /* A frame of the previous canvas still being presented stays so. */
        if (draw->state[i] != REP4_FRAME_PRESENTING) {
            draw->state[i] = REP4_FRAME_FREE;
        }
    }
}

void rep4_draw_area(rep4_draw_t *draw, uint32_t widget, uint16_t width, uint16_t height)
{
    draw->widget = widget;
    draw->width = width <= draw->info.width ? width : draw->info.width;
    draw->height = height <= draw->info.height ? height : draw->info.height;
}

void rep4_draw_release(rep4_draw_t *draw)
{
    draw->held = false;
    draw->handle = 0;
    for (uint32_t i = 0; i < REP4_DRAW_FRAMES_MAX; i++) {
        if (draw->state[i] != REP4_FRAME_PRESENTING) {
            draw->state[i] = REP4_FRAME_FREE;
        }
    }
    if (draw->pending && draw->state[draw->submit.index] != REP4_FRAME_PRESENTING) {
        draw->pending = false; /* never taken: dropped */
    }
}

void rep4_draw_pause(rep4_draw_t *draw, bool paused)
{
    draw->paused = paused;
}

int32_t rep4_draw_acquire(rep4_draw_t *draw, uint32_t *index)
{
    if (!draw->held || draw->paused) {
        return REP_ERR_BUSY;
    }
    for (uint32_t i = 0; i < draw->frames; i++) {
        if (draw->state[i] == REP4_FRAME_FREE) {
            draw->state[i] = REP4_FRAME_ACQUIRED;
            *index = i;
            return REP_OK;
        }
    }
    return REP_ERR_BUSY;
}

int32_t rep4_draw_submit(rep4_draw_t *draw, uint32_t index, const rep_draw_rect_t *dirty, uint64_t now_us)
{
    if (!draw->held || index >= draw->frames || draw->state[index] != REP4_FRAME_ACQUIRED) {
        return REP_ERR_INVALID;
    }
    rep_draw_rect_t rect = {0, 0, draw->width, draw->height};
    if (dirty != NULL) {
        rect = *dirty;
        if (rect.width == 0 || rect.height == 0 || rect.x < 0 || rect.y < 0 ||
            (uint32_t)rect.x + rect.width > draw->width || (uint32_t)rect.y + rect.height > draw->height) {
            return REP_ERR_INVALID;
        }
    }
    if (draw->pending || draw->paused) {
        return REP_ERR_BUSY;
    }
    draw->state[index] = REP4_FRAME_SUBMITTED;
    draw->sequence++;
    draw->pending = true;
    draw->submit.instance = draw->instance;
    draw->submit.canvas = draw->handle;
    draw->submit.index = index;
    draw->submit.sequence = draw->sequence;
    draw->submit.rect = rect;
    draw->submit.submitted_us = now_us;
    draw->submit.widget = draw->widget;
    return REP_OK;
}

bool rep4_draw_take(rep4_draw_t *draw, rep4_draw_submit_t *out)
{
    if (!draw->pending || draw->state[draw->submit.index] != REP4_FRAME_SUBMITTED) {
        return false;
    }
    draw->state[draw->submit.index] = REP4_FRAME_PRESENTING;
    *out = draw->submit;
    return true;
}

bool rep4_draw_presented(rep4_draw_t *draw, uint32_t sequence, uint32_t copy_us, uint64_t now_us,
                         rep_event_v4_t *event)
{
    if (!draw->pending || draw->submit.sequence != sequence ||
        draw->state[draw->submit.index] != REP4_FRAME_PRESENTING) {
        return false;
    }
    draw->state[draw->submit.index] = REP4_FRAME_FREE;
    draw->pending = false;
    if (!draw->held || draw->submit.canvas != draw->handle) {
        return false;
    }
    rep_draw_frame_done_t done;
    memset(&done, 0, sizeof(done));
    done.index = draw->submit.index;
    done.sequence = sequence;
    done.present_us = (uint32_t)(now_us - draw->submit.submitted_us);
    done.copy_us = copy_us;
    memset(event, 0, sizeof(*event));
    event->service = REP_SVC_DRAW;
    event->kind = REP_DRAW_EVENT_FRAME_DONE;
    event->revision = sequence;
    event->correlation = sequence;
    event->monotonic_us = now_us;
    event->payload_length = sizeof(done);
    memcpy(event->data, &done, sizeof(done));
    return true;
}

static uint16_t blend(uint16_t source, uint16_t destination, uint32_t alpha)
{
    uint32_t inverse = 255U - alpha;
    uint32_t red = (((source >> 11) & 0x1FU) * alpha + ((destination >> 11) & 0x1FU) * inverse + 127U) / 255U;
    uint32_t green = (((source >> 5) & 0x3FU) * alpha + ((destination >> 5) & 0x3FU) * inverse + 127U) / 255U;
    uint32_t blue = ((source & 0x1FU) * alpha + (destination & 0x1FU) * inverse + 127U) / 255U;
    return (uint16_t)((red << 11) | (green << 5) | blue);
}

void rep4_draw_blit(uint16_t *frame, uint32_t stride, uint16_t width, uint16_t height, int32_t x, int32_t y,
                    const rep4_draw_image_t *image)
{
    /* The visible part, in image coordinates. */
    int64_t left = x < 0 ? -(int64_t)x : 0;
    int64_t top = y < 0 ? -(int64_t)y : 0;
    int64_t right = image->width;
    int64_t bottom = image->height;
    if ((int64_t)x + right > width) {
        right = (int64_t)width - x;
    }
    if ((int64_t)y + bottom > height) {
        bottom = (int64_t)height - y;
    }
    if (left >= right || top >= bottom) {
        return;
    }
    /* Now 0 <= left < right <= image width, likewise rows, and the visible
     * part lies inside the frame: every value fits int32_t. */
    const uint8_t *palette = image->data;
    const uint8_t *pixels = palette + (uint32_t)image->palette_count * 4U;
    uint32_t row_bytes = image->format == REP_DRAW_RESOURCE_I4 ? ((uint32_t)image->width + 1U) / 2U : image->width;
    for (int32_t row = (int32_t)top; row < (int32_t)bottom; row++) {
        const uint8_t *source = pixels + (uint32_t)row * row_bytes;
        uint16_t *destination = (uint16_t *)((uint8_t *)frame + (uint32_t)(y + row) * stride);
        for (int32_t column = (int32_t)left; column < (int32_t)right; column++) {
            uint32_t index = 0;
            if (image->format == REP_DRAW_RESOURCE_I4) {
                uint8_t pair = source[column / 2];
                index = (column % 2) == 0 ? (uint32_t)(pair >> 4) : (uint32_t)(pair & 0x0FU);
            } else {
                index = source[column];
            }
            /* Indices were checked against palette_count at load. */
            const uint8_t *entry = palette + index * 4U;
            uint32_t alpha = entry[2];
            uint16_t color = (uint16_t)(entry[0] | (entry[1] << 8));
            uint32_t at = (uint32_t)(x + column);
            if (alpha == 255U) {
                destination[at] = color;
            } else if (alpha != 0U) {
                destination[at] = blend(color, destination[at], alpha);
            }
        }
    }
}
