/* Moneta (roadmap E1): a button throws a coin with the random service. */
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_random.h"
#include "rep/rep4_ui.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_UI, 1, 0, REP_UI_F_WIDGETS, 0),
              REP4_REQUIRE(REP_SVC_RANDOM, 1, 0, 0, 0));

static const rep_core_v1_t *core;
static const rep_ui_service_v1_t *ui;
static const rep_random_service_v1_t *random_service;
static rep_handle_t view;
static uint32_t result_label;
static uint32_t button;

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

static int32_t start(const rep_context_v4_t *context)
{
    const void *table = NULL;
    if (core->service_get(context->instance, REP_SVC_UI, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    ui = table;
    if (core->service_get(context->instance, REP_SVC_RANDOM, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    random_service = table;
    int32_t result = ui->view_open(context->instance, 0, &view);
    if (result == REP_OK) {
        result = create(context->instance, REP_UI_TYPE_LABEL, 90, "Moneta", &result_label);
    }
    if (result == REP_OK) {
        result = create(context->instance, REP_UI_TYPE_BUTTON, 200, "Rzu\xc4\x87", &button);
    }
    if (result == REP_OK) {
        static const char ready[] = "coin ready";
        (void)core->log(context->instance, REP_LOG_INFO, ready, sizeof(ready) - 1U);
    }
    return result;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    if (event->handle != view || event->kind != REP_UI_EVENT_INPUT) {
        return REP_OK;
    }
    rep_ui_input_event_t input;
    uint8_t *out = (uint8_t *)&input;
    for (uint32_t i = 0; i < sizeof(input); i++) {
        out[i] = event->data[i];
    }
    int32_t side = 0;
    if (input.widget != button || input.kind != REP_UI_INPUT_ACTIVATED ||
        random_service->uniform(context->instance, 0, 1, &side) != REP_OK) {
        return REP_OK;
    }
    const char *name = side == 0 ? "Orze\xc5\x82" : "Reszka";
    (void)ui->set_text(context->instance, result_label, name, length_of(name));
    (void)core->log(context->instance, REP_LOG_INFO, name, length_of(name));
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
