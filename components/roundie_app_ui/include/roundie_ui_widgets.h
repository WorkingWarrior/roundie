#pragma once
#include <stddef.h>
#include <stdint.h>

/* Widgets of the LVGL bridge: the firmware's internal description of what an
 * application's view holds. Not part of any application ABI (ABI 4
 * applications use include/rep/rep4_ui.h; ui4.c translates). */
#define REP3_EVENT_BUTTON UINT32_C(3)
#define REP3_ORIGIN_TOUCH UINT32_C(1)
#define REP3_ORIGIN_INJECTED UINT32_C(2)
#define REP_UI_VIEW UINT32_C(1)
#define REP_UI_LABEL UINT32_C(2)
#define REP_UI_BUTTON UINT32_C(3)
#define REP_UI_TEXT UINT32_C(1)
#define REP_UI_VISIBLE UINT32_C(2)
#define REP_UI_ENABLED UINT32_C(3)
#define REP_UI_TEXT_CAPACITY 96U
#define REP_UI_WIDGET_LIMIT 8U /* includes the view */
#define REP3_EVENT_VALUE UINT32_C(4)
#define REP_UI_LIST UINT32_C(4)        /* app box inside the circle; text "a\nb\nc" */
#define REP_UI_ARC_SLIDER UINT32_C(5)  /* system geometry: right edge arc */
#define REP_UI_EDGE_BUTTON UINT32_C(6) /* system geometry: bottom edge; BUTTON event */
#define REP_UI_DIALOG UINT32_C(7)      /* system geometry: modal; text "message\nOK[\nCancel]" */
#define REP_UI_CLOCK_HANDS UINT32_C(8) /* system geometry: dial ticks and hands; display only */
#define REP_UI_VALUE UINT32_C(4)       /* update.value: int32 bits */
#define REP_UI_COLOR UINT32_C(5)       /* update.value: 0xRRGGBB; see docs/watch-face.md */
#define REP_UI_OPTION_HIDDEN UINT32_C(1)
#define REP_UI_OPTION_NO_SECONDS UINT32_C(2)  /* CLOCK_HANDS without a second hand */
#define REP_UI_OPTION_FONT_MEDIUM UINT32_C(4) /* version-2 LABEL, 28 px */
#define REP_UI_OPTION_FONT_LARGE UINT32_C(8)  /* version-2 LABEL, 48 px */
#define REP_UI_OPTION_LONG_PRESS UINT32_C(16) /* CLOCK_HANDS: a long press sends BUTTON */
#define REP_UI_OPTION_SECOND_RING UINT32_C(32) /* CLOCK_HANDS: no ticks or hands; a ring fills to the second */
#define REP_UI_OPTION_TAP UINT32_C(64)        /* CLOCK_HANDS: a tap sends BUTTON; not with LONG_PRESS */
#define REP_UI_CLOCK_HANDS_PERIOD INT32_C(43200) /* CLOCK_HANDS value: seconds of 12 h */
#define REP_UI_LIST_ITEM_LIMIT 16U
#define REP_UI_SLIDER_RANGE_LIMIT INT32_C(1000000) /* |minimum|, |maximum| */

typedef struct {
    uint32_t version; /* 1 */
    uint32_t struct_size;
    uint32_t type;
    uint32_t parent; /* zero for view; otherwise exact current view handle */
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    uint32_t text_length;
    char text[REP_UI_TEXT_CAPACITY];
} rep_ui_widget_t;

typedef struct {
    uint32_t version; /* 1 */
    uint32_t struct_size;
    uint32_t widget;
    uint32_t property;
    uint32_t value; /* TEXT: byte length; VISIBLE/ENABLED: 0 or 1 */
    char text[REP_UI_TEXT_CAPACITY];
} rep_ui_update_t;

typedef struct {
    rep_ui_widget_t base; /* version 2, struct_size 148, type LABEL or LIST..CLOCK_HANDS */
    int32_t value;        /* LIST: index; ARC_SLIDER: value; CLOCK_HANDS: seconds of 12 h */
    int32_t minimum;      /* ARC_SLIDER only, otherwise 0 */
    int32_t maximum;      /* ARC_SLIDER only, otherwise 0 */
    uint32_t options;     /* REP_UI_OPTION_* */
} rep_ui_widget_v2_t;

/* Shadow state, owned by the system UI bridge and read without waiting for
 * the GUI. committed: value realized by the GUI (applied request or user input).
 * requested: newest accepted app value; equals committed when none is pending.
 * pending: 1 while an accepted VALUE (or LIST TEXT) request is not yet applied. */
_Static_assert(sizeof(rep_ui_widget_t) == 132, "widget");
_Static_assert(offsetof(rep_ui_widget_t, text) == 36, "widget text");
_Static_assert(sizeof(rep_ui_update_t) == 116, "widget update");
_Static_assert(sizeof(rep_ui_widget_v2_t) == 148, "round widget");
_Static_assert(offsetof(rep_ui_widget_v2_t, value) == 132, "round widget value");
