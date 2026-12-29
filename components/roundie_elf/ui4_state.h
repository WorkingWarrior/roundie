#pragma once
/* Pure state of the ABI 4 ui service (docs/device-services.md section 12.2,
 * rep/rep4_ui.h): the request format and each widget's input count. The GUI
 * bridge (roundie_app_ui) owns the widgets themselves. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_ui.h"
#include "roundie_ui_widgets.h"

#define REP4_UI_WIDGETS REP_UI_WIDGET_LIMIT /* the view included */

typedef struct {
    uint32_t widget;         /* bridge id; 0 free */
    uint16_t type;
    uint32_t activations;
    uint16_t width;          /* CANVAS: its size (set by the service) */
    uint16_t height;
} rep4_ui_widget_t;

typedef struct {
    bool open;               /* the bridge is this instance's */
    bool closing;            /* the view handle closed: destroy requested */
    uint32_t instance;
    rep_handle_t handle;     /* the view's subscription */
    uint32_t view;           /* bridge id of the view widget */
    uint32_t revision;       /* inputs posted */
    rep4_ui_widget_t widgets[REP4_UI_WIDGETS];
} rep4_ui_t;

/* The view's bridge request (version 1, the whole 360 x 360 view). */
void rep4_ui_view_request(rep_ui_widget_v2_t *out, uint16_t width, uint16_t height);
/* An application spec as a bridge request in `view`. REP_OK or
 * REP_ERR_INVALID (unknown type, reserved field, text length); the bridge
 * checks the rest of the format. */
int32_t rep4_ui_spec_request(const rep_ui_spec_t *spec, uint32_t view, rep_ui_widget_v2_t *out);
/* A text update as a bridge request. REP_OK or REP_ERR_INVALID (length). */
int32_t rep4_ui_text_request(uint32_t widget, const char *text, uint32_t length, rep_ui_update_t *out);
/* A scalar update. REP_OK or REP_ERR_INVALID (property, or a VISIBLE,
 * ENABLED or COLOR value out of range). */
int32_t rep4_ui_set_request(uint32_t widget, uint32_t property, int32_t value, rep_ui_update_t *out);

void rep4_ui_open(rep4_ui_t *ui, uint32_t instance, rep_handle_t handle, uint32_t view);
void rep4_ui_reset(rep4_ui_t *ui);
/* Records an accepted widget; false when the table is full. */
bool rep4_ui_add(rep4_ui_t *ui, uint32_t widget, uint16_t type);
/* The widget's entry, or NULL (never the view). */
rep4_ui_widget_t *rep4_ui_find(rep4_ui_t *ui, uint32_t widget);
/* Input from the bridge: counts it and builds the view's event. False for
 * an unknown widget. `button`: an activation, else a value. */
bool rep4_ui_input(rep4_ui_t *ui, uint32_t widget, bool button, int32_t value, uint64_t now_us,
                   rep_event_v4_t *event);
