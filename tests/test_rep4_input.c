/* ABI 4 input service state (components/roundie_elf/input4_state.c):
 * admission, gesture ids and the previous gesture's end, clamping, MOVE only
 * on change, LONG_PRESS, SWIPE_*, CANCEL, pause and latest(). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/input4_state.h"

#define MS 1000U

static rep_input_pointer_event_t payload(const rep_event_v4_t *event)
{
    rep_input_pointer_event_t pointer;
    assert(event->service == REP_SVC_INPUT);
    assert(event->kind == REP_INPUT_EVENT_POINTER);
    assert(event->payload_length == sizeof(pointer));
    memcpy(&pointer, event->data, sizeof(pointer));
    return pointer;
}

static void held(rep4_input_t *input)
{
    rep4_input_configure(input, 360, 360);
    assert(rep4_input_admit(input, 0, false) == REP_OK);
    rep4_input_hold(input, 3, 0x1234);
}

static void test_admit(void)
{
    rep4_input_t input;
    memset(&input, 0, sizeof(input));
    assert(rep4_input_admit(&input, 0, false) == REP_ERR_UNSUPPORTED);
    rep4_input_configure(&input, 360, 360);
    assert(input.info.struct_size == sizeof(rep_input_info_t));
    assert(input.info.pointers == 1 && input.info.buttons == 0);
    assert(rep4_input_admit(&input, 1, false) == REP_ERR_INVALID);
    assert(rep4_input_admit(&input, 0, false) == REP_OK);
    rep4_input_hold(&input, 3, 0x1234);
    assert(rep4_input_admit(&input, 0, true) == REP_ERR_BUSY);
    /* A closed subscription is released and the next one admitted. */
    assert(rep4_input_admit(&input, 0, false) == REP_OK);
    assert(!input.held);
    rep_event_v4_t event;
    assert(!rep4_input_press(&input, 10, 10, 0, &event));
}

static void test_gestures(void)
{
    rep4_input_t input;
    rep_event_v4_t event;
    rep_input_pointer_t latest;
    held(&input);
    assert(!rep4_input_latest(&input, &latest));
    assert(latest.struct_size == sizeof(latest) && latest.gesture == 0);
    assert(!rep4_input_lift(&input, 0, &event));
    assert(!rep4_input_cancel(&input, 0, &event));

    assert(rep4_input_press(&input, 100, 120, 1000 * MS, &event));
    rep_input_pointer_event_t pointer = payload(&event);
    assert(event.correlation == 1 && event.revision == 1 && event.monotonic_us == 1000 * MS);
    assert(pointer.phase == REP_INPUT_PHASE_DOWN && pointer.x == 100 && pointer.y == 120);
    assert(pointer.start_x == 100 && pointer.start_y == 120);
    assert(pointer.previous == 0 && pointer.previous_end == 0);
    /* The same position: nothing to post. */
    assert(!rep4_input_press(&input, 100, 120, 1010 * MS, &event));
    /* Clamped into the view. */
    assert(rep4_input_press(&input, -5, 400, 1020 * MS, &event));
    pointer = payload(&event);
    assert(pointer.phase == REP_INPUT_PHASE_MOVE && pointer.x == 0 && pointer.y == 359);
    assert(pointer.start_x == 100 && pointer.duration_ms == 20 && event.revision == 2);
    assert(rep4_input_lift(&input, 1900 * MS, &event)); /* too slow for a swipe */
    pointer = payload(&event);
    assert(pointer.phase == REP_INPUT_PHASE_UP && pointer.recognized == REP_INPUT_GESTURE_NONE);
    assert(rep4_input_latest(&input, &latest));
    assert(latest.gesture == 1 && latest.pointer.phase == REP_INPUT_PHASE_UP && latest.monotonic_us == 1900 * MS);

    /* The next gesture carries the previous one's end. */
    assert(rep4_input_press(&input, 50, 50, 2000 * MS, &event));
    pointer = payload(&event);
    assert(event.correlation == 2 && pointer.previous == 1 && pointer.previous_end == REP_INPUT_PHASE_UP);
    assert(rep4_input_cancel(&input, 2010 * MS, &event));
    assert(payload(&event).phase == REP_INPUT_PHASE_CANCEL);
    assert(!rep4_input_cancel(&input, 2020 * MS, &event));
    assert(!rep4_input_lift(&input, 2020 * MS, &event));
    assert(rep4_input_press(&input, 60, 60, 3000 * MS, &event));
    pointer = payload(&event);
    assert(event.correlation == 3 && pointer.previous == 2 && pointer.previous_end == REP_INPUT_PHASE_CANCEL);
}

static void test_long_press(void)
{
    rep4_input_t input;
    rep_event_v4_t event;
    held(&input);
    assert(rep4_input_press(&input, 180, 180, 0, &event));
    /* Small travel within the slop before the hold time. */
    assert(rep4_input_press(&input, 185, 178, 200 * MS, &event));
    assert(payload(&event).recognized == REP_INPUT_GESTURE_NONE);
    assert(!rep4_input_press(&input, 185, 178, 499 * MS, &event));
    /* Reported once, on a MOVE without position change. */
    assert(rep4_input_press(&input, 185, 178, 500 * MS, &event));
    rep_input_pointer_event_t pointer = payload(&event);
    assert(pointer.phase == REP_INPUT_PHASE_MOVE && pointer.recognized == REP_INPUT_GESTURE_LONG_PRESS);
    assert(!rep4_input_press(&input, 185, 178, 600 * MS, &event));
    /* Kept to the end, never turned into a swipe. */
    assert(rep4_input_press(&input, 300, 178, 700 * MS, &event));
    assert(rep4_input_lift(&input, 710 * MS, &event));
    assert(payload(&event).recognized == REP_INPUT_GESTURE_LONG_PRESS);

    /* Leaving the slop prevents it. */
    assert(rep4_input_press(&input, 180, 180, 1000 * MS, &event));
    assert(rep4_input_press(&input, 180 + REP4_INPUT_SLOP + 1, 180, 1100 * MS, &event));
    assert(!rep4_input_press(&input, 180 + REP4_INPUT_SLOP + 1, 180, 1700 * MS, &event));
    assert(rep4_input_lift(&input, 1800 * MS, &event));
    assert(payload(&event).recognized == REP_INPUT_GESTURE_NONE);
}

static uint16_t stroke(rep4_input_t *input, int32_t dx, int32_t dy, uint32_t ms)
{
    rep_event_v4_t event;
    static uint64_t base = 10000 * MS;
    base += 10000 * MS;
    assert(rep4_input_press(input, 180, 180, base, &event));
    if (dx != 0 || dy != 0) {
        assert(rep4_input_press(input, 180 + dx, 180 + dy, base + (uint64_t)ms * MS / 2U, &event));
    }
    assert(rep4_input_lift(input, base + (uint64_t)ms * MS, &event));
    return payload(&event).recognized;
}

static void test_swipe(void)
{
    rep4_input_t input;
    held(&input);
    assert(stroke(&input, -80, 10, 200) == REP_INPUT_GESTURE_SWIPE_LEFT);
    assert(stroke(&input, 80, -10, 200) == REP_INPUT_GESTURE_SWIPE_RIGHT);
    assert(stroke(&input, 5, -REP4_INPUT_SWIPE_MIN, 200) == REP_INPUT_GESTURE_SWIPE_UP);
    assert(stroke(&input, 0, 90, 200) == REP_INPUT_GESTURE_SWIPE_DOWN);
    /* Too short, diagonal, too slow. */
    assert(stroke(&input, REP4_INPUT_SWIPE_MIN - 1, 0, 200) == REP_INPUT_GESTURE_NONE);
    assert(stroke(&input, 80, 50, 200) == REP_INPUT_GESTURE_NONE);
    assert(stroke(&input, 80, 0, REP4_INPUT_SWIPE_MAX_MS + 1) == REP_INPUT_GESTURE_NONE);
    assert(stroke(&input, 0, 0, 100) == REP_INPUT_GESTURE_NONE);
}

static void test_pause(void)
{
    rep4_input_t input;
    rep_event_v4_t event;
    held(&input);
    assert(rep4_input_press(&input, 10, 10, 0, &event));
    /* Suspend: the gesture is cancelled first, then no new one starts. */
    assert(rep4_input_cancel(&input, 10 * MS, &event));
    rep4_input_pause(&input, true);
    assert(!rep4_input_press(&input, 20, 20, 20 * MS, &event));
    assert(!rep4_input_lift(&input, 30 * MS, &event));
    rep4_input_pause(&input, false);
    assert(rep4_input_press(&input, 20, 20, 40 * MS, &event));
    rep_input_pointer_event_t pointer = payload(&event);
    assert(event.correlation == 2 && pointer.previous_end == REP_INPUT_PHASE_CANCEL);
    /* Release: latest() is unavailable and nothing is posted. */
    rep4_input_release(&input);
    rep_input_pointer_t latest;
    assert(!rep4_input_latest(&input, &latest));
    assert(!rep4_input_lift(&input, 50 * MS, &event));
}

int main(void)
{
    test_admit();
    test_gestures();
    test_long_press();
    test_swipe();
    test_pause();
    puts("rep4 input: ok");
    return 0;
}
