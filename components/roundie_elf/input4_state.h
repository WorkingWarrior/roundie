#pragma once
/* Pure state of the ABI 4 input service (docs/device-services.md section
 * 12.4, rep/rep4_input.h): admission, one pointer gesture, recognitions. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_input.h"

#define REP4_INPUT_LONG_PRESS_MS 500U
#define REP4_INPUT_SWIPE_MIN 60U
#define REP4_INPUT_SWIPE_MAX_MS 800U
#define REP4_INPUT_SLOP 12 /* travel that still counts as holding still */

typedef struct {
    rep_input_info_t info;   /* configured once */
    bool held;               /* a subscription was granted */
    uint32_t instance;
    rep_handle_t handle;
    bool paused;             /* the instance is suspended: no new gesture */
    bool active;             /* a gesture is in progress */
    uint32_t gesture;        /* id of the current or last gesture */
    uint64_t down_us;
    uint32_t revision;
    rep_input_pointer_event_t pointer;
    uint64_t sampled_us;
} rep4_input_t;

void rep4_input_configure(rep4_input_t *input, uint16_t width, uint16_t height);
/* Checks a subscription request. `open` says whether the held subscription
 * is still open (a closed one is released). */
int32_t rep4_input_admit(rep4_input_t *input, uint32_t flags, bool open);
void rep4_input_hold(rep4_input_t *input, uint32_t instance, rep_handle_t handle);
void rep4_input_release(rep4_input_t *input);
/* Suspend (true) and resume (false) of the instance; cancel first. */
void rep4_input_pause(rep4_input_t *input, bool paused);
/* A touch sample, ignored while paused: DOWN when no gesture is active, else MOVE when the
 * position changed or LONG_PRESS was just recognised. False: nothing to post. */
bool rep4_input_press(rep4_input_t *input, int32_t x, int32_t y, uint64_t now_us, rep_event_v4_t *event);
/* The finger lifted: UP, with a SWIPE_* recognition. False without a gesture. */
bool rep4_input_lift(rep4_input_t *input, uint64_t now_us, rep_event_v4_t *event);
/* The system took the gesture: CANCEL. False without a gesture. */
bool rep4_input_cancel(rep4_input_t *input, uint64_t now_us, rep_event_v4_t *event);
/* latest(): false before the first gesture. */
bool rep4_input_latest(const rep4_input_t *input, rep_input_pointer_t *out);
