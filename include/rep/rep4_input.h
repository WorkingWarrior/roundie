/* REP ABI 4 input service, major 1 (REP_SVC_INPUT), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * One pointer (touch) inside the application's view, in logical coordinates
 * (docs/device-services.md section 12.4): (0, 0) is the view's top left,
 * describe() gives its size; the system scales to the panel. Until ABI 4 has
 * a `ui` view, the view is the whole screen while the application is in the
 * foreground.
 *
 * A touch is a gesture with an id that increases by one per gesture. It
 * begins with REP_INPUT_PHASE_DOWN, may move (MOVE) and always ends, with UP
 * when the finger lifts or CANCEL when the system takes it (a system gesture
 * or control, suspend, stop). Only one gesture exists at a time, so a new
 * gesture id means every earlier gesture has ended.
 *
 * Events are REP_INPUT_EVENT_POINTER state events: only the latest one waits
 * and an undelivered one is replaced (REP_EVENT_F_COALESCED), so moves are
 * coalesced and a slow application sees the current position. The end of a
 * gesture is never lost: an event of the next gesture carries the previous
 * gesture's id and how it ended. (Gestures that began and ended entirely
 * between two deliveries show only as a jump in the gesture id.) latest() reads the same state at any time.
 *
 * Recognitions: LONG_PRESS while the finger stays put for describe()'s
 * long_press_ms (reported once, on a MOVE event, then kept); a SWIPE_* on the
 * UP event of a quick stroke of at least swipe_min along one axis. The
 * position is always reported; an application may recognise more itself.
 *
 * While the application is suspended no events arrive; a gesture in progress
 * is cancelled at suspend. Closing the handle (core handle_close) ends the
 * subscription; at stop the system closes it. */
#ifndef REP_REP4_INPUT_H
#define REP_REP4_INPUT_H
#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Feature word 0. BUTTONS is not set on any current board (the BOOT key and
 * the power key belong to the system). */
#define REP_INPUT_F_POINTER UINT32_C(0x01)
#define REP_INPUT_F_BUTTONS UINT32_C(0x02)

typedef struct {
    uint32_t struct_size;
    uint16_t width;          /* the view in logical pixels */
    uint16_t height;
    uint16_t pointers;       /* 1 */
    uint16_t buttons;        /* 0 */
    uint16_t long_press_ms;  /* hold time of LONG_PRESS */
    uint16_t swipe_min;      /* travel of a SWIPE_*, logical pixels */
    uint32_t reserved;
} rep_input_info_t;

/* Gesture phases */
#define REP_INPUT_PHASE_DOWN UINT16_C(1)
#define REP_INPUT_PHASE_MOVE UINT16_C(2)
#define REP_INPUT_PHASE_UP UINT16_C(3)
#define REP_INPUT_PHASE_CANCEL UINT16_C(4)

/* Recognitions */
#define REP_INPUT_GESTURE_NONE UINT16_C(0)
#define REP_INPUT_GESTURE_SWIPE_LEFT UINT16_C(1)
#define REP_INPUT_GESTURE_SWIPE_RIGHT UINT16_C(2)
#define REP_INPUT_GESTURE_SWIPE_UP UINT16_C(3)
#define REP_INPUT_GESTURE_SWIPE_DOWN UINT16_C(4)
#define REP_INPUT_GESTURE_LONG_PRESS UINT16_C(5)

#define REP_INPUT_EVENT_POINTER UINT16_C(0x0100)

/* Payload of REP_INPUT_EVENT_POINTER (payload_length 24). The event's
 * correlation is the gesture id, its revision increases with every change,
 * its monotonic_us is the time of the touch sample. */
typedef struct {
    int16_t x;               /* current position */
    int16_t y;
    int16_t start_x;         /* position at DOWN */
    int16_t start_y;
    uint16_t phase;          /* REP_INPUT_PHASE_* */
    uint16_t recognized;     /* REP_INPUT_GESTURE_* of this gesture so far */
    uint32_t duration_ms;    /* since DOWN */
    uint32_t previous;       /* id of the previous gesture; 0 before the first */
    uint16_t previous_end;   /* its UP or CANCEL; 0 before the first */
    uint16_t reserved;
} rep_input_pointer_event_t;

/* latest(): the current or last gesture of the subscription. */
typedef struct {
    uint32_t struct_size;
    uint32_t gesture;        /* id; 0 before the first gesture */
    rep_input_pointer_event_t pointer;
    uint64_t monotonic_us;   /* time of the last sample */
} rep_input_pointer_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_INPUT, major 1 */
    int32_t (*describe)(uint32_t instance, rep_input_info_t *out);
    /* Opens this instance's pointer subscription. `flags` must be 0
     * (REP_ERR_INVALID otherwise); REP_ERR_BUSY when the instance already
     * holds one, REP_ERR_LIMIT when no subscription or event record is free. */
    int32_t (*subscribe)(uint32_t instance, uint32_t flags, rep_handle_t *out);
    /* A copy of the subscription's pointer state; REP_ERR_UNAVAILABLE
     * (struct zeroed but struct_size) without a subscription or before the
     * first gesture. */
    int32_t (*latest)(uint32_t instance, rep_input_pointer_t *out);
} rep_input_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_input_info_t) == 20, "input info");
REP_STATIC_ASSERT(sizeof(rep_input_pointer_event_t) == 24, "input pointer event");
REP_STATIC_ASSERT(sizeof(rep_input_pointer_event_t) <= REP_EVENT_DATA_SIZE, "input pointer event fits");
REP_STATIC_ASSERT(sizeof(rep_input_pointer_t) == 40, "input pointer state");
REP_STATIC_ASSERT(offsetof(rep_input_pointer_t, monotonic_us) == 32, "input pointer time");
REP_STATIC_ASSERT(sizeof(rep_input_service_v1_t) == 16 + 3 * sizeof(void *), "input v1 table");

#ifdef __cplusplus
}
#endif
#endif
