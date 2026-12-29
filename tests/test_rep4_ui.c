/* ABI 4 ui service state (components/roundie_elf/ui4_state.c): spec, text
 * and property requests as bridge requests, the widget table and the input
 * events with their activation counts. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/ui4_state.h"

static rep_ui_spec_t spec(uint16_t type)
{
    rep_ui_spec_t value;
    memset(&value, 0, sizeof(value));
    value.struct_size = sizeof(value);
    value.type = type;
    return value;
}

static void test_spec(void)
{
    rep_ui_widget_v2_t request;
    rep_ui_spec_t label = spec(REP_UI_TYPE_LABEL);
    label.x = -5;
    label.y = 20;
    label.width = 100;
    label.height = 40;
    label.options = REP_UI_OPT_FONT_LARGE;
    label.text_length = 3;
    memcpy(label.text, "abc", 3);
    assert(rep4_ui_spec_request(&label, 77, &request) == REP_OK);
    assert(request.base.version == 2 && request.base.struct_size == sizeof(request));
    assert(request.base.type == REP_UI_LABEL && request.base.parent == 77);
    assert(request.base.x == -5 && request.base.y == 20 && request.base.width == 100 && request.base.height == 40);
    assert(request.options == REP_UI_OPTION_FONT_LARGE && request.base.text_length == 3);
    assert(memcmp(request.base.text, "abc", 4) == 0); /* NUL-terminated copy */

    rep_ui_spec_t slider = spec(REP_UI_TYPE_ARC_SLIDER);
    slider.value = -7;
    slider.minimum = -1000000;
    slider.maximum = 1000000;
    assert(rep4_ui_spec_request(&slider, 1, &request) == REP_OK);
    assert(request.value == -7 && request.minimum == -1000000 && request.maximum == 1000000);

    rep_ui_spec_t button = spec(REP_UI_TYPE_BUTTON);
    button.text_length = 95;
    memset(button.text, 'x', 95);
    assert(rep4_ui_spec_request(&button, 1, &request) == REP_OK);
    assert(request.base.version == 1 && request.base.struct_size == sizeof(request.base));
    assert(request.base.text[95] == '\0');
    button.options = REP_UI_OPT_HIDDEN;
    assert(rep4_ui_spec_request(&button, 1, &request) == REP_ERR_INVALID);
    button.options = 0;
    button.value = 1;
    assert(rep4_ui_spec_request(&button, 1, &request) == REP_ERR_INVALID);

    rep_ui_spec_t bad = spec(REP_UI_TYPE_LABEL);
    bad.text_length = 96;
    assert(rep4_ui_spec_request(&bad, 1, &request) == REP_ERR_INVALID);
    bad = spec(REP_UI_TYPE_LABEL);
    bad.reserved = 1;
    assert(rep4_ui_spec_request(&bad, 1, &request) == REP_ERR_INVALID);
    assert(rep4_ui_spec_request(&(rep_ui_spec_t){.type = 1}, 1, &request) == REP_ERR_INVALID); /* VIEW */
    assert(rep4_ui_spec_request(&(rep_ui_spec_t){.type = 0}, 1, &request) == REP_ERR_INVALID);

    rep_ui_spec_t canvas = spec(REP_UI_TYPE_CANVAS);
    canvas.x = 80;
    canvas.y = 90;
    canvas.width = 200;
    canvas.height = 120;
    assert(rep4_ui_spec_request(&canvas, 3, &request) == REP_OK);
    assert(request.base.version == 2 && request.base.type == 9 && request.base.parent == 3);
    assert(request.base.width == 200 && request.base.height == 120 && request.options == 0);
    canvas.options = REP_UI_OPT_HIDDEN;
    assert(rep4_ui_spec_request(&canvas, 3, &request) == REP_OK);
    canvas.options = REP_UI_OPT_TAP;
    assert(rep4_ui_spec_request(&canvas, 3, &request) == REP_ERR_INVALID);
    canvas.options = 0;
    canvas.text_length = 1;
    assert(rep4_ui_spec_request(&canvas, 3, &request) == REP_ERR_INVALID);
    canvas.text_length = 0;
    canvas.value = 1;
    assert(rep4_ui_spec_request(&canvas, 3, &request) == REP_ERR_INVALID);
    assert(rep4_ui_spec_request(&(rep_ui_spec_t){.type = 10}, 1, &request) == REP_ERR_INVALID);

    rep4_ui_view_request(&request, 360, 360);
    assert(request.base.version == 1 && request.base.type == REP_UI_VIEW && request.base.parent == 0);
    assert(request.base.x == 0 && request.base.width == 360 && request.base.height == 360);
}

static void test_updates(void)
{
    rep_ui_update_t update;
    assert(rep4_ui_text_request(5, "hi", 2, &update) == REP_OK);
    assert(update.version == 1 && update.struct_size == sizeof(update) && update.widget == 5);
    assert(update.property == REP_UI_TEXT && update.value == 2 && memcmp(update.text, "hi", 3) == 0);
    assert(rep4_ui_text_request(5, NULL, 0, &update) == REP_OK && update.value == 0 && update.text[0] == 0);
    assert(rep4_ui_text_request(5, NULL, 1, &update) == REP_ERR_INVALID);
    char long_text[96];
    memset(long_text, 'y', sizeof(long_text));
    assert(rep4_ui_text_request(5, long_text, 95, &update) == REP_OK && update.text[95] == 0);
    assert(rep4_ui_text_request(5, long_text, 96, &update) == REP_ERR_INVALID);

    assert(rep4_ui_set_request(5, REP_UI_PROP_VISIBLE, 1, &update) == REP_OK && update.value == 1);
    assert(rep4_ui_set_request(5, REP_UI_PROP_ENABLED, 0, &update) == REP_OK);
    assert(rep4_ui_set_request(5, REP_UI_PROP_VISIBLE, 2, &update) == REP_ERR_INVALID);
    assert(rep4_ui_set_request(5, REP_UI_PROP_ENABLED, -1, &update) == REP_ERR_INVALID);
    assert(rep4_ui_set_request(5, REP_UI_PROP_COLOR, 0xffffff, &update) == REP_OK);
    assert(rep4_ui_set_request(5, REP_UI_PROP_COLOR, 0x1000000, &update) == REP_ERR_INVALID);
    assert(rep4_ui_set_request(5, REP_UI_PROP_COLOR, -1, &update) == REP_ERR_INVALID);
    assert(rep4_ui_set_request(5, REP_UI_PROP_VALUE, INT32_MIN, &update) == REP_OK);
    assert(update.value == UINT32_C(0x80000000));
    assert(rep4_ui_set_request(5, REP_UI_PROP_TEXT, 0, &update) == REP_ERR_INVALID); /* set_text */
    assert(rep4_ui_set_request(5, 6, 0, &update) == REP_ERR_INVALID);
}

static rep_ui_input_event_t input_of(const rep_event_v4_t *event)
{
    rep_ui_input_event_t input;
    assert(event->service == REP_SVC_UI && event->kind == REP_UI_EVENT_INPUT);
    assert(event->payload_length == sizeof(input));
    memcpy(&input, event->data, sizeof(input));
    return input;
}

static void test_table_and_input(void)
{
    rep4_ui_t ui;
    rep4_ui_reset(&ui);
    rep_event_v4_t event;
    assert(!rep4_ui_input(&ui, 10, true, 0, 1, &event)); /* not open */
    rep4_ui_open(&ui, 3, 0x4321, 9);
    assert(ui.open && ui.instance == 3 && ui.handle == 0x4321 && ui.view == 9);
    assert(rep4_ui_find(&ui, 0) == NULL && rep4_ui_find(&ui, 9) == NULL);
    for (uint32_t i = 0; i < REP4_UI_WIDGETS; i++) {
        assert(rep4_ui_add(&ui, 10 + i, REP_UI_TYPE_BUTTON));
    }
    assert(!rep4_ui_add(&ui, 99, REP_UI_TYPE_BUTTON));
    assert(rep4_ui_find(&ui, 12) != NULL && rep4_ui_find(&ui, 99) == NULL);

    assert(rep4_ui_input(&ui, 10, true, 1234, 500, &event));
    rep_ui_input_event_t input = input_of(&event);
    assert(event.handle == 0x4321 && event.revision == 1 && event.monotonic_us == 500);
    assert(input.widget == 10 && input.kind == REP_UI_INPUT_ACTIVATED && input.value == 0 && input.activations == 1);
    assert(rep4_ui_input(&ui, 11, false, -42, 600, &event));
    input = input_of(&event);
    assert(event.revision == 2 && input.widget == 11 && input.kind == REP_UI_INPUT_VALUE && input.value == -42);
    assert(input.activations == 1);
    assert(rep4_ui_input(&ui, 10, true, 0, 700, &event));
    assert(input_of(&event).activations == 2 && rep4_ui_find(&ui, 10)->activations == 2);
    assert(!rep4_ui_input(&ui, 99, true, 0, 800, &event)); /* unknown widget */
    assert(!rep4_ui_input(&ui, 9, true, 0, 800, &event));  /* the view takes no input */
    assert(event.revision == 3);

    rep4_ui_find(&ui, 13)->activations = UINT32_MAX; /* saturates */
    assert(rep4_ui_input(&ui, 13, true, 0, 900, &event) && input_of(&event).activations == UINT32_MAX);

    rep4_ui_reset(&ui);
    assert(!ui.open && rep4_ui_find(&ui, 10) == NULL);
}

int main(void)
{
    test_spec();
    test_updates();
    test_table_and_input();
    puts("rep4 ui state: requests, widget table and input events passed");
    return 0;
}
