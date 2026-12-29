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
    rep4_draw_configure(&draw, 360, 360, 2U * 259200U);
    assert(draw.info.stride == 720 && draw.info.frame_bytes == 259200 && draw.info.frames_max == 2);
    /* A widget is the service's to check against ui (draw4.c). */
    assert(rep4_draw_admit(&draw, 1, REP_DRAW_FORMAT_RGB565, 2, false) == REP_OK);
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

/* Frames count against limits.frame_quota_bytes, apart from the heap quota. */
static void test_frame_quota(void)
{
    rep4_draw_t draw;
    rep4_draw_configure(&draw, 360, 360, 259200U);
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 2, false) == REP_ERR_LIMIT);
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 1, false) == REP_OK);
    rep4_draw_configure(&draw, 360, 360, 0);
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 1, false) == REP_ERR_LIMIT);
    /* Arguments are checked before the quota. */
    assert(rep4_draw_admit(&draw, 0, REP_DRAW_FORMAT_RGB565, 3, false) == REP_ERR_INVALID);
}

static void test_cycle(void)
{
    rep4_draw_t draw;
    rep4_draw_configure(&draw, 360, 360, 2U * 259200U);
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
    assert(submit.sequence == 2 && submit.widget == 0);
}

/* A canvas in a ui CANVAS widget: its area is the widget's size at the
 * frame's origin; the submit names the widget. */
static void test_widget_area(void)
{
    rep4_draw_t draw;
    rep4_draw_configure(&draw, 360, 360, 2U * 259200U);
    rep4_draw_hold(&draw, 7, 0x11, 2);
    assert(draw.widget == 0 && draw.width == 360 && draw.height == 360);
    rep4_draw_area(&draw, 42, 200, 120);
    assert(draw.widget == 42 && draw.width == 200 && draw.height == 120);
    uint32_t index = 9;
    assert(rep4_draw_acquire(&draw, &index) == REP_OK);
    rep_draw_rect_t outside = {0, 100, 10, 21};
    assert(rep4_draw_submit(&draw, index, &outside, 0) == REP_ERR_INVALID);
    rep_draw_rect_t inside = {190, 110, 10, 10};
    assert(rep4_draw_submit(&draw, index, &inside, 0) == REP_OK);
    rep4_draw_submit_t submit;
    assert(rep4_draw_take(&draw, &submit) && submit.widget == 42 && submit.rect.x == 190);
    rep_event_v4_t event;
    assert(rep4_draw_presented(&draw, submit.sequence, 1, 10, &event));
    assert(rep4_draw_acquire(&draw, &index) == REP_OK);
    assert(rep4_draw_submit(&draw, index, NULL, 20) == REP_OK); /* the whole widget */
    assert(rep4_draw_take(&draw, &submit) && submit.rect.width == 200 && submit.rect.height == 120);
    rep4_draw_area(&draw, 43, 400, 400); /* clamped to the configured size */
    assert(draw.width == 360 && draw.height == 360);
    /* A new hold is the whole view again. */
    rep4_draw_hold(&draw, 7, 0x12, 1);
    assert(draw.widget == 0 && draw.width == 360);
}

static void test_pause(void)
{
    rep4_draw_t draw;
    rep4_draw_configure(&draw, 360, 360, 2U * 259200U);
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
    rep4_draw_configure(&draw, 360, 360, 2U * 259200U);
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
    /* Each canvas numbers its submits from 1. */
    rep4_draw_submit_t next;
    assert(rep4_draw_take(&draw, &next) && next.canvas == 0x13 && next.sequence == 1);
}

/* resource_draw: I4 nibble order, clipping on every edge, alpha 0, 255 and
 * a blend. */
static void test_blit(void)
{
    /* 3x2 I4: palette 0 white opaque, 1 black half, 2 anything transparent;
     * rows 0 1 2 / 2 1 0. */
    const uint8_t data[3 * 4 + 2 * 2] = {
        0xFF, 0xFF, 255, 0, 0x00, 0x00, 128, 0, 0x1F, 0x00, 0, 0, 0x01, 0x20, 0x21, 0x00,
    };
    rep4_draw_image_t image = {REP_DRAW_RESOURCE_I4, 3, 3, 2, data};
    uint16_t frame[4 * 3];
    for (uint32_t i = 0; i < 12; i++) {
        frame[i] = 0xF800; /* red */
    }
    rep4_draw_blit(frame, 8, 4, 3, 0, 0, &image);
    assert(frame[0] == 0xFFFF);           /* index 0 */
    assert(frame[1] == 0x7800);           /* black at 128 over red: red 31 -> 15 */
    assert(frame[2] == 0xF800);           /* transparent */
    assert(frame[3] == 0xF800);           /* outside the image */
    assert(frame[4] == 0xF800 && frame[5] == 0x7800 && frame[6] == 0xFFFF);
    for (uint32_t i = 0; i < 12; i++) {
        frame[i] = 0;
    }
    rep4_draw_blit(frame, 8, 4, 3, 2, 2, &image);   /* bottom right: 2x1 visible */
    assert(frame[10] == 0xFFFF && frame[11] == 0 && frame[9] == 0);
    rep4_draw_blit(frame, 8, 4, 3, -2, -1, &image); /* top left: column 2 of row 1 */
    assert(frame[0] == 0xFFFF && frame[1] == 0);
    rep4_draw_blit(frame, 8, 4, 3, 4, 0, &image);   /* fully outside */
    rep4_draw_blit(frame, 8, 4, 3, 0, -2, &image);
    rep4_draw_blit(frame, 8, 4, 3, INT32_MAX, INT32_MIN, &image);
    /* I8 1x1 with a stride wider than the row. */
    const uint8_t one[4 + 1] = {0x34, 0x12, 255, 0, 0};
    rep4_draw_image_t pixel = {REP_DRAW_RESOURCE_I8, 1, 1, 1, one};
    rep4_draw_blit(frame, 8, 4, 3, 3, 1, &pixel);
    assert(frame[7] == 0x1234);
}

int main(void)
{
    test_blit();
    test_admit();
    test_frame_quota();
    test_cycle();
    test_widget_area();
    test_pause();
    test_release();
    puts("rep4 draw: ok");
    return 0;
}
