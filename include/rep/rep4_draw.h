/* REP ABI 4 draw service, major 1 (REP_SVC_DRAW), minor 0: the canvas.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * docs/device-services.md section 12.5. The application rasterises into
 * frames the system lends it (section 10.1 rule 4) and submits them; the
 * system presents the submitted rectangle in the application's view and
 * scales it to the panel.
 *
 * canvas_attach() opens the instance's one canvas with 1 or 2 frames. Until
 * ABI 4 has a `ui` service, `widget` must be 0: the canvas is the whole view
 * (describe()'s width and height) while the application is in the foreground.
 * Frames keep their content between acquire and submit; the view keeps what
 * was presented outside the submitted rectangle.
 *
 *   frame_acquire  a free frame: its index and pixels. REP_ERR_BUSY when
 *                  every frame is acquired or waiting to be presented, or the
 *                  application is suspended.
 *   frame_submit   presents the dirty rectangle of an acquired frame (NULL:
 *                  the whole frame). REP_ERR_BUSY while an earlier submit is
 *                  not presented yet, or while suspended; the frame stays
 *                  acquired then. After REP_OK the frame belongs to the
 *                  system until its REP_DRAW_EVENT_FRAME_DONE.
 *
 * FRAME_DONE is a state event of the canvas handle (only the latest waits,
 * REP_EVENT_F_COALESCED): its correlation is the submit's sequence number,
 * its payload the frame now free again. Pace drawing by it.
 *
 * Pixels are RGB565, one uint16_t per pixel in the CPU's byte order (red in
 * bits 15..11), rows `stride` bytes apart. The memory stays valid until the
 * instance ends, so a late write cannot fault; it may show or be lost. Closing
 * the handle (core handle_close) detaches the canvas; the view keeps the last
 * presented picture until the application ends. */
#ifndef REP_REP4_DRAW_H
#define REP_REP4_DRAW_H
#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Feature word 0. RESOURCES (resource_load) is not offered yet. */
#define REP_DRAW_F_CANVAS UINT32_C(0x01)
#define REP_DRAW_F_RESOURCES UINT32_C(0x02)

#define REP_DRAW_FORMAT_RGB565 UINT32_C(0x01)

typedef struct {
    uint32_t struct_size;
    uint16_t width;          /* the canvas in logical pixels */
    uint16_t height;
    uint16_t frames_max;     /* 2 */
    uint16_t reserved0;
    uint32_t formats;        /* REP_DRAW_FORMAT_* */
    uint32_t frame_bytes;    /* one frame: stride * height */
    uint32_t stride;         /* bytes between rows */
    uint32_t alignment;      /* of a frame's first pixel */
} rep_draw_info_t;

typedef struct {
    int16_t x;
    int16_t y;
    uint16_t width;
    uint16_t height;
} rep_draw_rect_t;

typedef struct {
    uint32_t struct_size;
    uint32_t index;          /* for frame_submit */
    uint32_t stride;
    uint32_t format;
    uint16_t width;
    uint16_t height;
    uint32_t reserved;
    void *pixels;            /* lent: valid until the instance ends */
} rep_draw_frame_t;

#define REP_DRAW_EVENT_FRAME_DONE UINT16_C(0x0100)

/* Payload of REP_DRAW_EVENT_FRAME_DONE (payload_length 16). */
typedef struct {
    uint32_t index;          /* the frame, free again */
    uint32_t sequence;       /* of its submit (also the correlation) */
    uint32_t present_us;     /* submit to presented */
    uint32_t copy_us;        /* the system's copy of the rectangle */
} rep_draw_frame_done_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_DRAW, major 1 */
    int32_t (*describe)(uint32_t instance, rep_draw_info_t *out);
    /* REP_ERR_INVALID: widget not 0, an unknown format, frames not 1..frames_max;
     * REP_ERR_BUSY: the instance already has a canvas; REP_ERR_NO_MEMORY. */
    int32_t (*canvas_attach)(uint32_t instance, uint32_t widget, uint32_t format, uint32_t frames,
                             rep_handle_t *out);
    int32_t (*frame_acquire)(uint32_t instance, rep_handle_t canvas, rep_draw_frame_t *out);
    /* REP_ERR_INVALID: a frame not acquired, an empty rectangle or one
     * outside the canvas. */
    int32_t (*frame_submit)(uint32_t instance, rep_handle_t canvas, uint32_t index, const rep_draw_rect_t *dirty);
} rep_draw_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_draw_info_t) == 28, "draw info");
REP_STATIC_ASSERT(sizeof(rep_draw_rect_t) == 8, "draw rect");
REP_STATIC_ASSERT(offsetof(rep_draw_frame_t, pixels) == 24, "draw frame pixels");
REP_STATIC_ASSERT(sizeof(rep_draw_frame_t) == 24 + sizeof(void *), "draw frame");
REP_STATIC_ASSERT(sizeof(rep_draw_frame_done_t) == 16, "draw frame done");
REP_STATIC_ASSERT(sizeof(rep_draw_frame_done_t) <= REP_EVENT_DATA_SIZE, "draw frame done fits");
REP_STATIC_ASSERT(sizeof(rep_draw_service_v1_t) == 16 + 4 * sizeof(void *), "draw v1 table");

#ifdef __cplusplus
}
#endif
#endif
