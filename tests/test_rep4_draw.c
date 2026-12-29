/* ABI 4 draw service state (components/roundie_elf/draw4_state.c):
 * admission, acquire/submit/take/presented, one submit at a time, dirty
 * rectangles, pause, and frames presented after the canvas ended. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/draw4_state.h"

static void test_admit(void)
{
    rep4_draw_t draw;
    memset(&draw, 0, sizeof(draw));
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 2, false) == REP_ERR_UNSUPPORTED);
    rep4_draw_configure(&draw, 360, 360);
    assert(draw.info.stride == 720 && draw.info.frame_bytes == 259200 && draw.info.frames_max == 2);
    assert(rep4_draw_admit(&draw, 1, REP_DRAW_FORMAT_RGB565, 2, false) == REP_ERR_INVALID);
    assert(rep4_draw_admit(&draw, 0, 2, 2, false) == REP_ERR_INVALID);
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 0, false) == REP_ERR_INVALID);
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 3, false) == REP_ERR_INVALID);
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 2, false) == REP_OK);
    rep4_draw_hold(&draw, 7, 0x11, 2);
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 1, true) == REP_ERR_BUSY);
    /* A closed canvas is released and a new one admitted. */
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 1, false) == REP_OK);
    assert(!draw.held);
}

static void test_cycle(void)
{
    rep4_draw_t draw;
    rep4_draw_configure(&draw, 360, 360);
    rep4_draw_hold(&draw, 7, 0x11, 2);
    uint32_t first = 9;
    uint32_t second = 9;
    uint32_t third = 9;
    assert(rep4_draw_acquire(&draw, &first) == REP_OK && first == 0);
    assert(rep4_draw_acquire(&draw, &second) == REP_OK && second == 1);
    assert(rep4_draw_acquire(&draw, &third) == REP_ERR_BUSY);
    /* Only acquired frames, and rectangles inside the canvas. */
    assert(rep4_draw_submit(&draw, 2, NULL, 0) == REP_ERR_INVALID);
    rep_draw_rect_t outside = {300, 0, 61, 10};
    assert(rep4_draw_submit(&draw, first, &outside, 0) == REP_ERR_INVALID);
    rep_draw_rect_t empty = {0, 0, 0, 10};
    assert(rep4_draw_submit(&draw, first, &empty, 0) == REP_ERR_INVALID);
    rep_draw_rect_t negative = {-1, 0, 10, 10};
    assert(rep4_draw_submit(&draw, first, &negative, 0) == REP_ERR_INVALID);
    rep_draw_rect_t dirty = {10, 20, 30, 40};
    assert(rep4_draw_submit(&draw, first, &dirty, 1000) == REP_OK);
    assert(rep4_draw_submit(&draw, first, NULL, 1000) == REP_ERR_INVALID); /* no longer acquired */
    assert(rep4_draw_submit(&draw, second, NULL, 1000) == REP_ERR_BUSY);   /* one at a time */
    rep4_draw_submit_t submit;
    assert(rep4_draw_take(&draw, &submit));
    assert(submit.index == first && submit.sequence == 1 && submit.instance == 7 && submit.canvas == 0x11);
    assert(submit.rect.x == 10 && submit.rect.y == 20 && submit.rect.width == 30 && submit.rect.height == 40);
    assert(!rep4_draw_take(&draw, &submit));
    rep_event_v4_t event;
    assert(!rep4_draw_presented(&draw, 2, 5, 4000, &event)); /* another sequence */
    assert(rep4_draw_presented(&draw, 1, 5, 4000, &event));
    assert(event.service == REP_SVC_DRAW && event.kind == REP_DRAW_EVENT_FRAME_DONE);
    assert(event.correlation == 1 && event.payload_length == sizeof(rep_draw_frame_done_t));
    rep_draw_frame_done_t done;
    memcpy(&done, event.data, sizeof(done));
    assert(done.index == first && done.sequence == 1 && done.present_us == 3000 && done.copy_us == 5);
    /* The presented frame is free again; the whole canvas by default. */
    assert(rep4_draw_submit(&draw, second, NULL, 5000) == REP_OK);
    assert(rep4_draw_acquire(&draw, &third) == REP_OK && third == first);
    assert(rep4_draw_take(&draw, &submit) && submit.rect.width == 360 && submit.rect.height == 360);
    assert(submit.sequence == 2);
}

static void test_pause(void)
{
    rep4_draw_t draw;
    rep4_draw_configure(&draw, 360, 360);
    rep4_draw_hold(&draw, 7, 0x11, 1);
    uint32_t index = 9;
    assert(rep4_draw_acquire(&draw, &index) == REP_OK);
    rep4_draw_pause(&draw, true);
    uint32_t other = 9;
    assert(rep4_draw_acquire(&draw, &other) == REP_ERR_BUSY);
    assert(rep4_draw_submit(&draw, index, NULL, 0) == REP_ERR_BUSY);
    rep4_draw_pause(&draw, false);
    assert(rep4_draw_submit(&draw, index, NULL, 0) == REP_OK);
}

static void test_release(void)
{
    rep4_draw_t draw;
    rep4_draw_configure(&draw, 360, 360);
    rep4_draw_hold(&draw, 7, 0x11, 2);
    uint32_t index = 9;
    rep4_draw_submit_t submit;
    rep_event_v4_t event;
    /* A submit not taken is dropped with the canvas. */
    assert(rep4_draw_acquire(&draw, &index) == REP_OK);
    assert(rep4_draw_submit(&draw, index, NULL, 0) == REP_OK);
    rep4_draw_release(&draw);
    assert(!rep4_draw_take(&draw, &submit));
    assert(rep4_draw_acquire(&draw, &index) == REP_ERR_BUSY);
    /* A frame being presented completes without an event; a new canvas does
     * not see the old one's FRAME_DONE. */
    rep4_draw_hold(&draw, 7, 0x12, 2);
    assert(rep4_draw_acquire(&draw, &index) == REP_OK);
    assert(rep4_draw_submit(&draw, index, NULL, 0) == REP_OK);
    assert(rep4_draw_take(&draw, &submit));
    rep4_draw_release(&draw);
    rep4_draw_hold(&draw, 7, 0x13, 2);
    uint32_t other = 9;
    assert(rep4_draw_acquire(&draw, &other) == REP_OK && other != submit.index);
    assert(rep4_draw_submit(&draw, other, NULL, 0) == REP_ERR_BUSY); /* still presenting */
    assert(!rep4_draw_presented(&draw, submit.sequence, 0, 10, &event));
    assert(rep4_draw_submit(&draw, other, NULL, 0) == REP_OK);
}

int main(void)
{
    test_admit();
    test_cycle();
    test_pause();
    test_release();
    puts("rep4 draw: ok");
    return 0;
}
