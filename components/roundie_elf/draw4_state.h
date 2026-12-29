#pragma once
/* Pure state of the ABI 4 draw service (docs/device-services.md section
 * 12.5, rep/rep4_draw.h): admission and the frames of the one canvas. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_draw.h"

#define REP4_DRAW_FRAMES_MAX 2U

typedef enum {
    REP4_FRAME_FREE = 0,
    REP4_FRAME_ACQUIRED,   /* the application draws into it */
    REP4_FRAME_SUBMITTED,  /* waiting for the GUI */
    REP4_FRAME_PRESENTING, /* the GUI copies it */
} rep4_frame_state_t;

/* A submitted frame as the GUI takes it. */
typedef struct {
    uint32_t instance;
    rep_handle_t canvas;
    uint32_t index;
    uint32_t sequence;
    rep_draw_rect_t rect;
    uint64_t submitted_us;
    uint32_t widget;         /* the canvas's ui CANVAS widget; 0: the whole view */
} rep4_draw_submit_t;

typedef struct {
    rep_draw_info_t info;    /* configured once */
    uint32_t frame_quota;    /* limits.frame_quota_bytes */
    bool held;               /* a canvas was granted */
    uint32_t instance;
    rep_handle_t handle;
    uint32_t frames;         /* in use by the canvas */
    uint32_t widget;         /* ui CANVAS widget of the canvas; 0: the whole view */
    uint16_t width;          /* the canvas's drawable area, at the frame's origin */
    uint16_t height;
    bool paused;
    uint8_t state[REP4_DRAW_FRAMES_MAX];
    uint32_t sequence;       /* of the last submit */
    bool pending;            /* a submit waits for the GUI or is presented */
    rep4_draw_submit_t submit;
} rep4_draw_t;

/* `frame_quota`: bytes of frames an instance may hold (limits). */
void rep4_draw_configure(rep4_draw_t *draw, uint16_t width, uint16_t height, uint32_t frame_quota);
/* Checks canvas_attach's arguments; REP_ERR_LIMIT when `frames` frames
 * exceed the frame quota. `open` says whether the held canvas is
 * still open (a closed one is released). */
int32_t rep4_draw_admit(rep4_draw_t *draw, uint32_t widget, uint32_t format, uint32_t frames, bool open);
/* `widget` is checked by the service (a ui CANVAS widget, or 0). */
void rep4_draw_hold(rep4_draw_t *draw, uint32_t instance, rep_handle_t handle, uint32_t frames);
/* After hold: the canvas draws into ui CANVAS `widget` of width x height
 * (at most the configured size); hold sets 0 and the configured size. */
void rep4_draw_area(rep4_draw_t *draw, uint32_t widget, uint16_t width, uint16_t height);
/* The canvas ends: a frame the GUI presents still completes with
 * rep4_draw_presented(), without an event. */
void rep4_draw_release(rep4_draw_t *draw);
void rep4_draw_pause(rep4_draw_t *draw, bool paused);
/* REP_OK with the index of a free frame, now acquired; REP_ERR_BUSY. */
int32_t rep4_draw_acquire(rep4_draw_t *draw, uint32_t *index);
/* REP_OK: the frame waits for the GUI (`dirty` NULL: the whole canvas). */
int32_t rep4_draw_submit(rep4_draw_t *draw, uint32_t index, const rep_draw_rect_t *dirty, uint64_t now_us);
/* GUI: the waiting submit, now being presented; false without one. */
bool rep4_draw_take(rep4_draw_t *draw, rep4_draw_submit_t *out);
/* GUI: the taken submit `sequence` is presented (or dropped): its frame is
 * free. True with the FRAME_DONE event to post to the canvas. */
bool rep4_draw_presented(rep4_draw_t *draw, uint32_t sequence, uint32_t copy_us, uint64_t now_us,
                         rep_event_v4_t *event);
/* A loaded resource (format REP_DRAW_RESOURCE_*): `data` is the palette
 * (palette_count entries: RGB565 u16 little endian, alpha u8, zero u8), then
 * the rows (I4: two pixels a byte, high nibble first). */
typedef struct {
    uint8_t format;
    uint16_t palette_count;
    uint16_t width;
    uint16_t height;
    const uint8_t *data;
} rep4_draw_image_t;
/* Draws `image` with its top-left corner at (x, y) into an RGB565 frame,
 * clipped to it; alpha 0 leaves a pixel, 255 replaces it, others blend. */
void rep4_draw_blit(uint16_t *frame, uint32_t stride, uint16_t width, uint16_t height, int32_t x, int32_t y,
                    const rep4_draw_image_t *image);
