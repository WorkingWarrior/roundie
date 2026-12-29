/* Minutnik (roadmap E4a): arms a system deadline, which fires even after the
 * application is closed, and shows the time left. */
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_deadline.h"
#include "rep/rep4_ui.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_UI, 1, 0, REP_UI_F_WIDGETS, 0),
              REP4_REQUIRE(REP_SVC_DEADLINE, 1, 0, 0, 0));

#define MINUTES 1U
#define TICK_US 500000U

static const rep_core_v1_t *core;
static const rep_ui_service_v1_t *ui;
static const rep_deadline_service_v1_t *deadline;
static rep_handle_t view;
static rep_handle_t tick;
static uint32_t left_label;
static uint32_t start_button;
static uint32_t cancel_button;
static uint32_t shown_seconds = UINT32_MAX;
static const char KEY[] = "minutnik";

static uint32_t length_of(const char *text)
{
    uint32_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

static int32_t create(uint32_t instance, uint16_t type, int16_t y, const char *text, uint32_t *widget)
{
    rep_ui_spec_t spec = {0};
    spec.struct_size = sizeof(spec);
    spec.type = type;
    spec.x = 80;
    spec.y = y;
    spec.width = 200;
    spec.height = 60;
    spec.options = type == REP_UI_TYPE_LABEL ? REP_UI_OPT_FONT_LARGE : 0; /* buttons take none */
    spec.text_length = length_of(text);
    for (uint32_t i = 0; i < spec.text_length; i++) {
        spec.text[i] = text[i];
    }
    return ui->create(instance, view, &spec, widget);
}

/* "m:ss" left, or "--:--" without an armed deadline. */
static void show(uint32_t instance)
{
    rep_deadline_state_t state;
    state.struct_size = sizeof(state);
    if (deadline->read(instance, KEY, sizeof(KEY) - 1U, &state) != REP_OK) {
        return;
    }
    uint32_t seconds = state.state == REP_DEADLINE_ARMED ? (state.remaining_ms + 999U) / 1000U : 0U;
    if (seconds == shown_seconds) {
        return;
    }
    shown_seconds = seconds;
    char value[8] = "--:--";
    if (state.state == REP_DEADLINE_ARMED) {
        value[0] = (char)('0' + seconds / 600U % 10U);
        value[1] = (char)('0' + seconds / 60U % 10U);
        value[3] = (char)('0' + seconds % 60U / 10U);
        value[4] = (char)('0' + seconds % 10U);
    }
    (void)ui->set_text(instance, left_label, value, 5);
}

static int32_t start(const rep_context_v4_t *context)
{
    const void *table = NULL;
    if (core->service_get(context->instance, REP_SVC_UI, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    ui = table;
    if (core->service_get(context->instance, REP_SVC_DEADLINE, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    deadline = table;
    int32_t result = ui->view_open(context->instance, 0, &view);
    if (result == REP_OK) {
        result = create(context->instance, REP_UI_TYPE_LABEL, 70, "--:--", &left_label);
    }
    /* "Start" last: the bridge's development injection addresses it. */
    if (result == REP_OK) {
        result = create(context->instance, REP_UI_TYPE_BUTTON, 240, "Anuluj", &cancel_button);
    }
    if (result == REP_OK) {
        result = create(context->instance, REP_UI_TYPE_BUTTON, 160, "Start 1 min", &start_button);
    }
    if (result == REP_OK) {
        result = core->timer_start(context->instance, TICK_US, 0, &tick);
    }
    return result;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    if (event->handle == view && event->kind == REP_UI_EVENT_INPUT) {
        rep_ui_input_event_t input;
        uint8_t *out = (uint8_t *)&input;
        for (uint32_t i = 0; i < sizeof(input); i++) {
            out[i] = event->data[i];
        }
        if (input.kind == REP_UI_INPUT_ACTIVATED && input.widget == start_button) {
            if (deadline->arm(context->instance, KEY, sizeof(KEY) - 1U, MINUTES * 60000U) == REP_OK) {
                static const char armed[] = "minutnik armed";
                (void)core->log(context->instance, REP_LOG_INFO, armed, sizeof(armed) - 1U);
            }
        } else if (input.kind == REP_UI_INPUT_ACTIVATED && input.widget == cancel_button) {
            (void)deadline->cancel(context->instance, KEY, sizeof(KEY) - 1U);
        }
    }
    show(context->instance);
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    .abi = REP4_ABI,
    .struct_size = sizeof(descriptor),
    .start = start,
    .on_event = on_event,
};

const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    core = table;
    return &descriptor;
}
