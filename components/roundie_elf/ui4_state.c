/* Pure state of the ABI 4 ui service (ui4_state.h). */
#include <string.h>
#include "ui4_state.h"

/* The ABI 4 names keep the ABI 3 values, so a request passes unchanged. */
_Static_assert(REP_UI_TYPE_LABEL == REP_UI_LABEL && REP_UI_TYPE_BUTTON == REP_UI_BUTTON &&
               REP_UI_TYPE_LIST == REP_UI_LIST && REP_UI_TYPE_ARC_SLIDER == REP_UI_ARC_SLIDER &&
               REP_UI_TYPE_EDGE_BUTTON == REP_UI_EDGE_BUTTON && REP_UI_TYPE_DIALOG == REP_UI_DIALOG &&
               REP_UI_TYPE_CLOCK_HANDS == REP_UI_CLOCK_HANDS, "ui widget types");
_Static_assert(REP_UI_PROP_TEXT == REP_UI_TEXT && REP_UI_PROP_VISIBLE == REP_UI_VISIBLE &&
               REP_UI_PROP_ENABLED == REP_UI_ENABLED && REP_UI_PROP_VALUE == REP_UI_VALUE &&
               REP_UI_PROP_COLOR == REP_UI_COLOR, "ui properties");
_Static_assert(REP_UI_OPT_HIDDEN == REP_UI_OPTION_HIDDEN && REP_UI_OPT_NO_SECONDS == REP_UI_OPTION_NO_SECONDS &&
               REP_UI_OPT_FONT_MEDIUM == REP_UI_OPTION_FONT_MEDIUM &&
               REP_UI_OPT_FONT_LARGE == REP_UI_OPTION_FONT_LARGE &&
               REP_UI_OPT_LONG_PRESS == REP_UI_OPTION_LONG_PRESS &&
               REP_UI_OPT_SECOND_RING == REP_UI_OPTION_SECOND_RING && REP_UI_OPT_TAP == REP_UI_OPTION_TAP,
               "ui options");
_Static_assert(REP_UI_TEXT_MAX + 1U == REP_UI_TEXT_CAPACITY, "ui text");
_Static_assert(REP_UI_VIEW_WIDGETS + 1U == REP_UI_WIDGET_LIMIT, "ui widgets");

void rep4_ui_view_request(rep_ui_widget_v2_t *out, uint16_t width, uint16_t height)
{
    memset(out, 0, sizeof(*out));
    out->base.version = 1;
    out->base.struct_size = sizeof(out->base);
    out->base.type = REP_UI_VIEW;
    out->base.width = width;
    out->base.height = height;
}

int32_t rep4_ui_spec_request(const rep_ui_spec_t *spec, uint32_t view, rep_ui_widget_v2_t *out)
{
    memset(out, 0, sizeof(*out));
    if (spec->type < REP_UI_TYPE_LABEL || spec->type > REP_UI_TYPE_CANVAS || spec->reserved != 0 ||
        spec->text_length > REP_UI_TEXT_MAX) {
        return REP_ERR_INVALID;
    }
    /* BUTTON is a version-1 request with no value fields; the others are
     * version 2. */
    bool button = spec->type == REP_UI_TYPE_BUTTON;
    if (button && (spec->options != 0 || spec->value != 0 || spec->minimum != 0 || spec->maximum != 0)) {
        return REP_ERR_INVALID;
    }
    /* CANVAS: geometry only (the bridge checks it), optionally HIDDEN. */
    if (spec->type == REP_UI_TYPE_CANVAS &&
        (spec->text_length != 0 || (spec->options & ~REP_UI_OPT_HIDDEN) != 0 || spec->value != 0 ||
         spec->minimum != 0 || spec->maximum != 0)) {
        return REP_ERR_INVALID;
    }
    out->base.version = button ? 1 : 2;
    out->base.struct_size = button ? sizeof(out->base) : sizeof(*out);
    out->base.type = spec->type;
    out->base.parent = view;
    out->base.x = spec->x;
    out->base.y = spec->y;
    out->base.width = spec->width;
    out->base.height = spec->height;
    out->base.text_length = spec->text_length;
    memcpy(out->base.text, spec->text, spec->text_length);
    out->value = spec->value;
    out->minimum = spec->minimum;
    out->maximum = spec->maximum;
    out->options = spec->options;
    return REP_OK;
}

int32_t rep4_ui_text_request(uint32_t widget, const char *text, uint32_t length, rep_ui_update_t *out)
{
    memset(out, 0, sizeof(*out));
    if (length > REP_UI_TEXT_MAX || (length != 0 && text == NULL)) {
        return REP_ERR_INVALID;
    }
    out->version = 1;
    out->struct_size = sizeof(*out);
    out->widget = widget;
    out->property = REP_UI_TEXT;
    out->value = length;
    if (length != 0) {
        memcpy(out->text, text, length);
    }
    return REP_OK;
}

int32_t rep4_ui_set_request(uint32_t widget, uint32_t property, int32_t value, rep_ui_update_t *out)
{
    memset(out, 0, sizeof(*out));
    bool valid = false;
    if (property == REP_UI_PROP_VISIBLE || property == REP_UI_PROP_ENABLED) {
        valid = value == 0 || value == 1;
    } else if (property == REP_UI_PROP_COLOR) {
        valid = value >= 0 && value <= 0xffffff;
    } else if (property == REP_UI_PROP_VALUE) {
        valid = true;
    }
    if (!valid) {
        return REP_ERR_INVALID;
    }
    out->version = 1;
    out->struct_size = sizeof(*out);
    out->widget = widget;
    out->property = property;
    out->value = (uint32_t)value;
    return REP_OK;
}

void rep4_ui_open(rep4_ui_t *ui, uint32_t instance, rep_handle_t handle, uint32_t view)
{
    memset(ui, 0, sizeof(*ui));
    ui->open = true;
    ui->instance = instance;
    ui->handle = handle;
    ui->view = view;
}

void rep4_ui_reset(rep4_ui_t *ui)
{
    memset(ui, 0, sizeof(*ui));
}

bool rep4_ui_add(rep4_ui_t *ui, uint32_t widget, uint16_t type)
{
    for (uint32_t i = 0; i < REP4_UI_WIDGETS; i++) {
        if (ui->widgets[i].widget == 0) {
            ui->widgets[i] = (rep4_ui_widget_t){widget, type, 0, 0, 0};
            return true;
        }
    }
    return false;
}

rep4_ui_widget_t *rep4_ui_find(rep4_ui_t *ui, uint32_t widget)
{
    if (widget == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < REP4_UI_WIDGETS; i++) {
        if (ui->widgets[i].widget == widget) {
            return &ui->widgets[i];
        }
    }
    return NULL;
}

bool rep4_ui_input(rep4_ui_t *ui, uint32_t widget, bool button, int32_t value, uint64_t now_us,
                   rep_event_v4_t *event)
{
    rep4_ui_widget_t *entry = rep4_ui_find(ui, widget);
    if (!ui->open || entry == NULL) {
        return false;
    }
    if (entry->activations != UINT32_MAX) {
        entry->activations++;
    }
    ui->revision++;
    rep_ui_input_event_t input = {
        .widget = widget,
        .kind = button ? REP_UI_INPUT_ACTIVATED : REP_UI_INPUT_VALUE,
        .value = button ? 0 : value,
        .activations = entry->activations,
    };
    memset(event, 0, sizeof(*event));
    event->service = REP_SVC_UI;
    event->kind = REP_UI_EVENT_INPUT;
    event->handle = ui->handle;
    event->revision = ui->revision;
    event->payload_length = sizeof(input);
    event->monotonic_us = now_us;
    memcpy(event->data, &input, sizeof(input));
    return true;
}
