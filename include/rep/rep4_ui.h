/* REP ABI 4 ui service, major 1 (REP_SVC_UI), minor 0: retained widgets.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * docs/device-services.md section 12.2. The ABI 3 widget set and its round
 * widgets on ABI 4 status codes. The system's GUI task owns the widget tree;
 * a call only queues a request, so a widget id is acceptance of the request,
 * not proof that the widget exists on the screen.
 *
 *   view_open   the instance's one view (REP_ERR_BUSY for a second, or while
 *               a draw canvas holds the whole view; a canvas in a CANVAS
 *               widget shares it). The view handle is a subscription:
 *               widget input arrives on it as REP_UI_EVENT_INPUT. The view
 *               shows once its queued widgets are realised, and while the
 *               instance is in the foreground. handle_close() removes it
 *               (the GUI removes it at the next ui call or at stop).
 *   create      queues a widget in the view; *out_widget is its id. The view
 *               holds at most REP_UI_VIEW_WIDGETS widgets.
 *   set         VISIBLE, ENABLED (0 or 1), VALUE (int32) or COLOR (0xRRGGBB).
 *               Widget 0 is the view itself, for COLOR (its background) only.
 *   set_text    TEXT, `length` bytes of UTF-8, at most REP_UI_TEXT_MAX.
 *   widget_state  the widget's committed and requested value and how many
 *               times the user activated or changed it.
 *
 * Input events are state events of the view handle: only the latest waits
 * (REP_EVENT_F_COALESCED). Nothing is lost: `activations` of each widget
 * counts every press and every user change; after a coalesced event read
 * widget_state() of the widgets that matter.
 *
 * Refusals: REP_ERR_INVALID bad argument or format; REP_ERR_STALE not this
 * view's or a closed view's widget; REP_ERR_BUSY the request queue is full
 * or the view is changing (suspend, resume), retry later; REP_ERR_LIMIT the
 * view is full; REP_ERR_IO the GUI failed this view (it accepts nothing more
 * until it is closed).
 *
 * Geometry is in logical pixels of the 360 x 360 view (describe()). LABEL,
 * BUTTON and LIST take x, y, width and height (LIST inside the circle);
 * ARC_SLIDER, EDGE_BUTTON, DIALOG and CLOCK_HANDS are placed by the system
 * (all four zero), one of each per view. Text of LIST and DIALOG is
 * newline-separated ("a\nb", "message\nOK[\nCancel]").
 *
 * CANVAS (REP_UI_F_CANVAS) is a rectangle of the view (x, y, width, height
 * inside the 360 x 360 view; no text, values or options but HIDDEN; one per
 * view) that shows a draw canvas: pass its id to draw's canvas_attach. The
 * canvas's frames keep their stride; the area drawn and submitted is the
 * widget's width x height at the frame's origin. It takes no input in 1.0. */
#ifndef REP_REP4_UI_H
#define REP_REP4_UI_H
#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define REP_UI_F_WIDGETS UINT32_C(0x01) /* LABEL, BUTTON */
#define REP_UI_F_ROUND UINT32_C(0x02)   /* LIST, ARC_SLIDER, EDGE_BUTTON, DIALOG, CLOCK_HANDS */
#define REP_UI_F_CANVAS UINT32_C(0x04)  /* CANVAS: a draw canvas in the view */

#define REP_UI_TYPE_LABEL UINT16_C(2)
#define REP_UI_TYPE_BUTTON UINT16_C(3)      /* activation: a tap */
#define REP_UI_TYPE_LIST UINT16_C(4)        /* value: the selected index */
#define REP_UI_TYPE_ARC_SLIDER UINT16_C(5)  /* value: minimum..maximum */
#define REP_UI_TYPE_EDGE_BUTTON UINT16_C(6) /* activation: a tap */
#define REP_UI_TYPE_DIALOG UINT16_C(7)      /* value: 1 first button, 2 second; then hidden */
#define REP_UI_TYPE_CLOCK_HANDS UINT16_C(8) /* value: seconds of 12 h; activation with TAP or LONG_PRESS */
#define REP_UI_TYPE_CANVAS UINT16_C(9)      /* a draw canvas; display only */

#define REP_UI_PROP_TEXT UINT32_C(1)
#define REP_UI_PROP_VISIBLE UINT32_C(2)
#define REP_UI_PROP_ENABLED UINT32_C(3)
#define REP_UI_PROP_VALUE UINT32_C(4)
#define REP_UI_PROP_COLOR UINT32_C(5)

#define REP_UI_OPT_HIDDEN UINT32_C(0x01)
#define REP_UI_OPT_NO_SECONDS UINT32_C(0x02)  /* CLOCK_HANDS */
#define REP_UI_OPT_FONT_MEDIUM UINT32_C(0x04) /* LABEL, 28 px */
#define REP_UI_OPT_FONT_LARGE UINT32_C(0x08)  /* LABEL, 48 px */
#define REP_UI_OPT_LONG_PRESS UINT32_C(0x10)  /* CLOCK_HANDS */
#define REP_UI_OPT_SECOND_RING UINT32_C(0x20) /* CLOCK_HANDS */
#define REP_UI_OPT_TAP UINT32_C(0x40)         /* CLOCK_HANDS */

#define REP_UI_TEXT_MAX 95U
#define REP_UI_VIEW_WIDGETS 7U

typedef struct {
    uint32_t struct_size;
    uint16_t width;          /* the view, logical pixels */
    uint16_t height;
    uint16_t widgets;        /* REP_UI_VIEW_WIDGETS */
    uint16_t text_max;       /* REP_UI_TEXT_MAX bytes */
    uint16_t list_items;     /* LIST items, at most */
    uint16_t safe_radius;    /* round widgets keep every corner within it */
    int32_t slider_limit;    /* |minimum| and |maximum| of ARC_SLIDER */
    int32_t clock_period;    /* CLOCK_HANDS values are 0..clock_period-1 */
} rep_ui_info_t;

typedef struct {
    uint32_t struct_size;
    uint16_t type;           /* REP_UI_TYPE_* */
    uint16_t reserved;       /* 0 */
    int16_t x;
    int16_t y;
    int16_t width;
    int16_t height;
    uint32_t options;        /* REP_UI_OPT_* */
    int32_t value;           /* LIST, ARC_SLIDER, CLOCK_HANDS; else 0 */
    int32_t minimum;         /* ARC_SLIDER; else 0 */
    int32_t maximum;         /* ARC_SLIDER; else 0 */
    uint32_t text_length;    /* bytes of text, 0..REP_UI_TEXT_MAX */
    char text[96];           /* UTF-8, not NUL-terminated; unused bytes 0 */
} rep_ui_spec_t;

#define REP_UI_EVENT_INPUT UINT16_C(0x0100)
#define REP_UI_INPUT_ACTIVATED UINT16_C(1) /* BUTTON, EDGE_BUTTON, CLOCK_HANDS */
#define REP_UI_INPUT_VALUE UINT16_C(2)     /* LIST, ARC_SLIDER, DIALOG */

typedef struct {
    uint32_t widget;         /* the widget of the latest input */
    uint16_t kind;           /* REP_UI_INPUT_* */
    uint16_t reserved;
    int32_t value;           /* VALUE: the value the user set */
    uint32_t activations;    /* that widget's count, as in widget_state */
} rep_ui_input_event_t;

typedef struct {
    uint32_t struct_size;
    int32_t committed;       /* the value on the screen (value widgets) */
    int32_t requested;       /* the newest accepted value; committed when none waits */
    uint32_t pending;        /* 1 while a requested value is not shown yet */
    uint32_t activations;    /* presses and user changes since create */
} rep_ui_widget_state_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_UI, major 1 */
    int32_t (*describe)(uint32_t instance, rep_ui_info_t *out);
    /* `flags` must be 0. */
    int32_t (*view_open)(uint32_t instance, uint32_t flags, rep_handle_t *out);
    int32_t (*create)(uint32_t instance, rep_handle_t view, const rep_ui_spec_t *spec, uint32_t *out_widget);
    int32_t (*set)(uint32_t instance, uint32_t widget, uint32_t property, int32_t value);
    int32_t (*set_text)(uint32_t instance, uint32_t widget, const char *text, uint32_t length);
    int32_t (*widget_state)(uint32_t instance, uint32_t widget, rep_ui_widget_state_t *out);
} rep_ui_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_ui_info_t) == 24, "ui info");
REP_STATIC_ASSERT(sizeof(rep_ui_spec_t) == 132, "ui spec");
REP_STATIC_ASSERT(offsetof(rep_ui_spec_t, text) == 36, "ui spec text");
REP_STATIC_ASSERT(sizeof(rep_ui_input_event_t) == 16, "ui input event");
REP_STATIC_ASSERT(sizeof(rep_ui_input_event_t) <= REP_EVENT_DATA_SIZE, "ui input event fits");
REP_STATIC_ASSERT(sizeof(rep_ui_widget_state_t) == 20, "ui widget state");
REP_STATIC_ASSERT(sizeof(rep_ui_service_v1_t) == 16 + 6 * sizeof(void *), "ui v1 table");

#ifdef __cplusplus
}
#endif
#endif
