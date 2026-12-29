/* Pure state of the ABI 4 input service (input4_state.h). */
#include <string.h>
#include "input4_state.h"

void rep4_input_configure(rep4_input_t *input, uint16_t width, uint16_t height)
{
    memset(input, 0, sizeof(*input));
    input->info.struct_size = sizeof(input->info);
    input->info.width = width;
    input->info.height = height;
    input->info.pointers = 1;
    input->info.buttons = 0;
    input->info.long_press_ms = REP4_INPUT_LONG_PRESS_MS;
    input->info.swipe_min = REP4_INPUT_SWIPE_MIN;
}

int32_t rep4_input_admit(rep4_input_t *input, uint32_t flags, bool open)
{
    if (flags != 0) {
        return REP_ERR_INVALID;
    }
    if (input->info.width == 0) {
        return REP_ERR_UNSUPPORTED;
    }
    if (input->held && open) {
        return REP_ERR_BUSY;
    }
    if (input->held) {
        rep4_input_release(input);
    }
    return REP_OK;
}

void rep4_input_hold(rep4_input_t *input, uint32_t instance, rep_handle_t handle)
{
    input->held = true;
    input->instance = instance;
    input->handle = handle;
    input->paused = false;
    input->active = false;
    input->gesture = 0;
    input->revision = 0;
    memset(&input->pointer, 0, sizeof(input->pointer));
    input->sampled_us = 0;
}

void rep4_input_release(rep4_input_t *input)
{
    input->held = false;
    input->instance = 0;
    input->handle = 0;
    input->active = false;
}

void rep4_input_pause(rep4_input_t *input, bool paused)
{
    input->paused = paused;
}

static int16_t clamp(int32_t value, uint16_t size)
{
    if (value < 0) {
        return 0;
    }
    if (value >= (int32_t)size) {
        return (int16_t)(size - 1U);
    }
    return (int16_t)value;
}

static uint32_t abs32(int32_t value)
{
    return value < 0 ? (uint32_t)(-value) : (uint32_t)value;
}

static void emit(rep4_input_t *input, uint16_t phase, uint64_t now_us, rep_event_v4_t *event)
{
    input->pointer.phase = phase;
    input->pointer.duration_ms = (uint32_t)((now_us - input->down_us) / 1000U);
    input->sampled_us = now_us;
    input->revision++;
    memset(event, 0, sizeof(*event));
    event->service = REP_SVC_INPUT;
    event->kind = REP_INPUT_EVENT_POINTER;
    event->revision = input->revision;
    event->correlation = input->gesture;
    event->monotonic_us = now_us;
    event->payload_length = sizeof(input->pointer);
    memcpy(event->data, &input->pointer, sizeof(input->pointer));
}

bool rep4_input_press(rep4_input_t *input, int32_t x, int32_t y, uint64_t now_us, rep_event_v4_t *event)
{
    if (!input->held || input->paused) {
        return false;
    }
    int16_t cx = clamp(x, input->info.width);
    int16_t cy = clamp(y, input->info.height);
    if (!input->active) {
        uint32_t previous = input->gesture;
        uint16_t previous_end = input->pointer.phase;
        input->active = true;
        input->gesture++;
        input->down_us = now_us;
        memset(&input->pointer, 0, sizeof(input->pointer));
        input->pointer.x = cx;
        input->pointer.y = cy;
        input->pointer.start_x = cx;
        input->pointer.start_y = cy;
        input->pointer.previous = previous;
        input->pointer.previous_end = previous == 0 ? 0 : previous_end;
        emit(input, REP_INPUT_PHASE_DOWN, now_us, event);
        return true;
    }
    bool moved = cx != input->pointer.x || cy != input->pointer.y;
    input->pointer.x = cx;
    input->pointer.y = cy;
    bool still = abs32(cx - input->pointer.start_x) <= REP4_INPUT_SLOP &&
        abs32(cy - input->pointer.start_y) <= REP4_INPUT_SLOP;
    bool long_press = false;
    if (input->pointer.recognized == REP_INPUT_GESTURE_NONE && still &&
        now_us - input->down_us >= (uint64_t)input->info.long_press_ms * 1000U) {
        input->pointer.recognized = REP_INPUT_GESTURE_LONG_PRESS;
        long_press = true;
    }
    if (!moved && !long_press) {
        return false;
    }
    emit(input, REP_INPUT_PHASE_MOVE, now_us, event);
    return true;
}

static uint16_t swipe(const rep4_input_t *input, uint64_t now_us)
{
    if (input->pointer.recognized != REP_INPUT_GESTURE_NONE ||
        now_us - input->down_us > (uint64_t)REP4_INPUT_SWIPE_MAX_MS * 1000U) {
        return REP_INPUT_GESTURE_NONE;
    }
    int32_t dx = input->pointer.x - input->pointer.start_x;
    int32_t dy = input->pointer.y - input->pointer.start_y;
    uint32_t ax = abs32(dx);
    uint32_t ay = abs32(dy);
    /* One axis: at least swipe_min along it and twice the cross travel. */
    if (ax >= input->info.swipe_min && ax >= 2U * ay) {
        return dx < 0 ? REP_INPUT_GESTURE_SWIPE_LEFT : REP_INPUT_GESTURE_SWIPE_RIGHT;
    }
    if (ay >= input->info.swipe_min && ay >= 2U * ax) {
        return dy < 0 ? REP_INPUT_GESTURE_SWIPE_UP : REP_INPUT_GESTURE_SWIPE_DOWN;
    }
    return REP_INPUT_GESTURE_NONE;
}

bool rep4_input_lift(rep4_input_t *input, uint64_t now_us, rep_event_v4_t *event)
{
    if (!input->held || !input->active) {
        return false;
    }
    uint16_t recognized = swipe(input, now_us);
    if (recognized != REP_INPUT_GESTURE_NONE) {
        input->pointer.recognized = recognized;
    }
    input->active = false;
    emit(input, REP_INPUT_PHASE_UP, now_us, event);
    return true;
}

bool rep4_input_cancel(rep4_input_t *input, uint64_t now_us, rep_event_v4_t *event)
{
    if (!input->held || !input->active) {
        return false;
    }
    input->active = false;
    emit(input, REP_INPUT_PHASE_CANCEL, now_us, event);
    return true;
}

bool rep4_input_latest(const rep4_input_t *input, rep_input_pointer_t *out)
{
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    if (!input->held || input->gesture == 0) {
        return false;
    }
    out->gesture = input->gesture;
    out->pointer = input->pointer;
    out->monotonic_us = input->sampled_us;
    return true;
}
