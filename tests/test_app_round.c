/* Round UI: the widget bridge, its renderer and real LVGL 9.5 on the host.
 * The application path to these widgets is covered by test_rep4_ui.c and
 * test_app_ui.c. */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "rep/rep_app_v3.h"
#include "roundie_app_ui.h"
#include "roundie_fonts.h"
#include "../components/roundie_app_ui/ui_private.h"

static TaskHandle_t current_task;
static int64_t mock_clock;
static lv_obj_t *home;
static uint16_t pixels[360 * 20];

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return current_task;
}

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    return malloc(size);
}

void heap_caps_free(void *memory)
{
    free(memory);
}

int64_t esp_timer_get_time(void)
{
    return mock_clock;
}

void vTaskDelay(TickType_t ticks)
{
    mock_clock += (int64_t)ticks * 1000;
    TaskHandle_t saved = current_task;
    current_task = (void *)2;
    roundie_ui_gui_pump();
    current_task = saved;
    lv_tick_inc(ticks);
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *data)
{
    (void)area;
    (void)data;
    lv_display_flush_ready(display);
}

static void pump(void)
{
    vTaskDelay(10);
}

static roundie_ui_status_t ui_status(void)
{
    roundie_ui_status_t result;
    roundie_ui_status(&result);
    return result;
}

/* GUI-task touch: LVGL changes the value, then reports it as a widget would. */
static void touch_value(lv_obj_t *object, int32_t value)
{
    TaskHandle_t saved = current_task;
    current_task = (void *)2;
    if (lv_obj_check_type(object, &lv_roller_class)) {
        lv_roller_set_selected(object, (uint32_t)value, LV_ANIM_OFF);
    } else {
        lv_arc_set_value(object, value);
    }
    lv_obj_send_event(object, LV_EVENT_VALUE_CHANGED, NULL);
    current_task = saved;
}

static void send_input(lv_obj_t *object, lv_event_code_t code)
{
    TaskHandle_t saved = current_task;
    current_task = (void *)2;
    lv_obj_send_event(object, code, NULL);
    current_task = saved;
}

static void click(lv_obj_t *object)
{
    send_input(object, LV_EVENT_CLICKED);
}

static struct {
    unsigned count;
    uint32_t type;
    uint32_t widget;
    uint32_t payload;
    bool coalesce;
    bool valid_at_post;
} sunk;
static bool sink_accepts = true;

static bool sink(uint32_t generation, uint32_t type, uint32_t widget, uint32_t payload,
                 bool coalesce, int64_t time)
{
    (void)generation;
    (void)time;
    if (!sink_accepts) {
        return false;
    }
    sunk.count++;
    sunk.type = type;
    sunk.widget = widget;
    sunk.payload = payload;
    sunk.coalesce = coalesce;
    /* The executor may deliver before the bridge's sink call returns; the
     * event must already pass the delivery check (manager.c) here. */
    sunk.valid_at_post = roundie_ui_event_valid(generation, type, widget, payload);
    return true;
}

static rep_ui_widget_v2_t round_widget(uint32_t type, uint32_t parent, const char *text)
{
    rep_ui_widget_v2_t widget = {0};
    widget.base.version = 2;
    widget.base.struct_size = sizeof(widget);
    widget.base.type = type;
    widget.base.parent = parent;
    widget.base.text_length = (uint32_t)strlen(text);
    memcpy(widget.base.text, text, widget.base.text_length + 1);
    return widget;
}

static int32_t set_value(uint32_t generation, uint32_t widget, uint32_t property, uint32_t value,
                         const char *text)
{
    rep_ui_update_t update = {1, sizeof(update), widget, property, value, ""};
    if (text != NULL) {
        update.value = (uint32_t)strlen(text);
        memcpy(update.text, text, update.value + 1);
    }
    return roundie_ui_update(generation, &update);
}

static void shadow(uint32_t generation, uint32_t widget, int32_t committed, int32_t requested,
                   uint32_t pending)
{
    int32_t actual_committed;
    int32_t actual_requested;
    uint32_t actual_pending;
    assert(roundie_ui_shadow(generation, widget, &actual_committed, &actual_requested, &actual_pending));
    assert(actual_committed == committed && actual_requested == requested && actual_pending == pending);
}

static void inside(lv_obj_t *object)
{
    lv_area_t area;
    lv_obj_update_layout(object);
    lv_obj_get_coords(object, &area);
    assert(roundie_ui_box_in_circle(area.x1, area.y1, area.x2 - area.x1 + 1, area.y2 - area.y1 + 1));
    assert(area.y1 >= 60); /* below the navigation safe area */
}

static void bridge_tests(void)
{
    uint32_t generation = 2000;
    assert(roundie_ui_open(generation, sink));
    rep_ui_widget_v2_t view_request = {0};
    view_request.base = (rep_ui_widget_t){1, sizeof(rep_ui_widget_t), REP_UI_VIEW, 0, 0, 0, 360, 360, 0, ""};
    uint32_t view = roundie_ui_create(generation, &view_request);
    assert(view != 0);

    /* Format and round-geometry refusals. */
    rep_ui_widget_v2_t list_request = round_widget(REP_UI_LIST, view, "Red\nGreen\nBlue");
    list_request.base.x = 60;
    list_request.base.y = 100;
    list_request.base.width = 180;
    list_request.base.height = 132;
    list_request.value = 1;
    rep_ui_widget_v2_t invalid = list_request;
    invalid.base.version = 1;
    invalid.base.struct_size = sizeof(rep_ui_widget_t);
    assert(roundie_ui_create(generation, &invalid) == 0); /* round types need version 2 */
    invalid = list_request;
    invalid.base.x = 0;
    invalid.base.y = 0;
    assert(roundie_ui_create(generation, &invalid) == 0); /* corner outside the circle */
    invalid = list_request;
    invalid.base.height = 40;
    assert(roundie_ui_create(generation, &invalid) == 0); /* below the touch minimum */
    invalid = list_request;
    invalid.value = 3;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = round_widget(REP_UI_LIST, view, "a\n\nb");
    invalid.base.x = 60;
    invalid.base.y = 100;
    invalid.base.width = 180;
    invalid.base.height = 132;
    assert(roundie_ui_create(generation, &invalid) == 0); /* empty item */
    invalid = round_widget(REP_UI_LIST, view, "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\nm\nn\no\np\nq");
    invalid.base.x = 60;
    invalid.base.y = 100;
    invalid.base.width = 180;
    invalid.base.height = 132;
    assert(roundie_ui_create(generation, &invalid) == 0); /* 17 items */
    invalid = list_request;
    invalid.options = 2;
    assert(roundie_ui_create(generation, &invalid) == 0);

    rep_ui_widget_v2_t arc_request = round_widget(REP_UI_ARC_SLIDER, view, "");
    arc_request.minimum = -10;
    arc_request.maximum = 10;
    arc_request.value = 5;
    invalid = arc_request;
    invalid.base.width = 100;
    assert(roundie_ui_create(generation, &invalid) == 0); /* geometry is the system's */
    invalid = arc_request;
    invalid.minimum = 10;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = arc_request;
    invalid.value = 11;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = arc_request;
    invalid.maximum = REP_UI_SLIDER_RANGE_LIMIT + 1;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = round_widget(REP_UI_ARC_SLIDER, view, "x");
    invalid.maximum = 1;
    assert(roundie_ui_create(generation, &invalid) == 0); /* no text */
    invalid = round_widget(REP_UI_DIALOG, view, "Only a message");
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = round_widget(REP_UI_DIALOG, view, "M\nA\nB\nC");
    assert(roundie_ui_create(generation, &invalid) == 0);

    uint32_t list = roundie_ui_create(generation, &list_request);
    uint32_t arc = roundie_ui_create(generation, &arc_request);
    rep_ui_widget_v2_t edge_request = round_widget(REP_UI_EDGE_BUTTON, view, "Reset");
    uint32_t edge = roundie_ui_create(generation, &edge_request);
    rep_ui_widget_v2_t dialog_request = round_widget(REP_UI_DIALOG, view, "Reset?\nYes\nNo");
    dialog_request.options = REP_UI_OPTION_HIDDEN;
    uint32_t dialog = roundie_ui_create(generation, &dialog_request);
    assert(list != 0 && arc != 0 && edge != 0 && dialog != 0);
    /* One system-placed widget of each kind per view. */
    assert(roundie_ui_create(generation, &arc_request) == 0);
    assert(roundie_ui_create(generation, &edge_request) == 0);
    assert(roundie_ui_create(generation, &dialog_request) == 0);
    shadow(generation, list, 1, 1, 1); /* accepted, not yet realized */
    assert(!roundie_ui_shadow(generation, edge, &(int32_t){0}, &(int32_t){0}, &(uint32_t){0}));
    assert(!roundie_ui_shadow(generation + 1, list, &(int32_t){0}, &(int32_t){0}, &(uint32_t){0}));

    assert(roundie_ui_transition(generation, ROUNDIE_UI_SHOW));
    shadow(generation, list, 1, 1, 0);
    shadow(generation, arc, 5, 5, 0);
    shadow(generation, dialog, 0, 0, 0);
    lv_obj_t *root = lv_screen_active();
    lv_obj_t *roller = lv_obj_get_child(root, 0);
    lv_obj_t *arc_object = lv_obj_get_child(root, 1);
    lv_obj_t *edge_object = lv_obj_get_child(root, 2);
    lv_obj_t *dialog_object = lv_obj_get_child(root, 3);
    /* An input read can hit-test the slider before the next layout refresh.
     * A zero-size arc then put its centre at the root origin, and LVGL's
     * lv_atan2(0, 0) divided by zero: a device panic on 0.3.51 (M8). */
    lv_point_t root_origin = {0, 0};
    assert(lv_indev_search_obj(root, &root_origin) != arc_object);
    assert(lv_obj_check_type(roller, &lv_roller_class) && lv_roller_get_selected(roller) == 1);
    assert(lv_obj_check_type(arc_object, &lv_arc_class) && lv_arc_get_value(arc_object) == 5);
    assert(lv_obj_has_flag(dialog_object, LV_OBJ_FLAG_HIDDEN));
    inside(roller);
    inside(edge_object);
    lv_obj_t *primary = lv_obj_get_child(dialog_object, 1);
    lv_obj_t *secondary = lv_obj_get_child(dialog_object, 2);
    inside(primary);
    inside(secondary);
    assert(lv_obj_get_height(primary) >= 44 && lv_obj_get_height(edge_object) >= 44);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(dialog_object, 0)), "Reset?") == 0);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(primary, 0)), "Yes") == 0);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(secondary, 0)), "No") == 0);
    /* Touch routing through LVGL hit testing: the full-panel arc object lies
     * above the list but owns only its ring on the right edge. */
    lv_obj_update_layout(root);
    lv_point_t list_centre = {150, 166};
    lv_point_t list_right = {235, 105};
    lv_point_t ring = {335, 180};
    lv_point_t ring_inner = {317, 180};
    lv_point_t left_ring = {25, 180};
    assert(lv_indev_search_obj(root, &list_centre) == roller);
    assert(lv_indev_search_obj(root, &list_right) == roller);
    assert(lv_indev_search_obj(root, &ring) == arc_object);
    assert(lv_indev_search_obj(root, &ring_inner) == arc_object);
    assert(lv_indev_search_obj(root, &left_ring) != arc_object);
    roundie_ui_status_t ui = ui_status();
    assert(ui.error == 0 && ui.lvgl_bytes <= 12288);
    printf("Round widgets retained %" PRIu32 " LVGL bytes in %" PRIu32 " objects\n",
           ui.lvgl_bytes, ui.realized_objects);

    /* Touch commits in GUI order; a superseded event is stale at delivery. */
    touch_value(roller, 2);
    assert(sunk.type == REP3_EVENT_VALUE && sunk.widget == list && sunk.payload == 2 && sunk.coalesce);
    shadow(generation, list, 2, 2, 0);
    assert(roundie_ui_event_valid(generation, REP3_EVENT_VALUE, list, 2));
    touch_value(roller, 0);
    assert(!roundie_ui_event_valid(generation, REP3_EVENT_VALUE, list, 2));

    /* An app request outstanding during touch: the request wins once applied. */
    assert(set_value(generation, arc, REP_UI_VALUE, 11, NULL) == -1);
    assert(set_value(generation, arc, REP_UI_VALUE, (uint32_t)-11, NULL) == -1);
    assert(set_value(generation, arc, REP_UI_VALUE, (uint32_t)-7, NULL) == 0);
    shadow(generation, arc, 5, -7, 1);
    touch_value(arc_object, 9);
    shadow(generation, arc, 9, -7, 1);
    pump();
    shadow(generation, arc, -7, -7, 0);
    assert(lv_arc_get_value(arc_object) == -7);
    assert(!roundie_ui_event_valid(generation, REP3_EVENT_VALUE, arc, 9));
    assert(set_value(generation, edge, REP_UI_VALUE, 0, NULL) == -1);
    assert(set_value(generation, arc, REP_UI_TEXT, 0, "no") == -1);
    assert(set_value(generation, dialog, REP_UI_TEXT, 0, "Only") == -1); /* field count fixed */

    /* New list items select the first; validation uses the accepted count. */
    assert(set_value(generation, list, REP_UI_TEXT, 0, "One\nTwo") == 0);
    shadow(generation, list, 0, 0, 1);
    assert(set_value(generation, list, REP_UI_VALUE, 2, NULL) == -1);
    assert(set_value(generation, list, REP_UI_VALUE, 1, NULL) == 0);
    pump();
    shadow(generation, list, 1, 1, 0);
    assert(lv_roller_get_option_count(roller) == 2 && lv_roller_get_selected(roller) == 1);

    /* Dialog: hidden choices are refused; shown, a choice hides it. */
    unsigned rejected = ui_status().input_rejected;
    assert(roundie_ui_inject_value(generation, dialog, 1));
    assert(!roundie_ui_inject_value(generation, dialog, 1)); /* one pending injection */
    pump();
    assert(ui_status().input_rejected == rejected + 2);
    assert(set_value(generation, dialog, REP_UI_VISIBLE, 1, NULL) == 0);
    pump();
    assert(!lv_obj_has_flag(dialog_object, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_get_index(dialog_object) == (int32_t)lv_obj_get_child_count(root) - 1);
    click(secondary);
    assert(sunk.widget == dialog && sunk.payload == 2 && !sunk.coalesce && sunk.valid_at_post);
    assert(lv_obj_has_flag(dialog_object, LV_OBJ_FLAG_HIDDEN));
    shadow(generation, dialog, 2, 2, 0);
    assert(roundie_ui_event_valid(generation, REP3_EVENT_VALUE, dialog, 2));
    unsigned count = sunk.count;
    click(primary);
    assert(sunk.count == count); /* hidden: no further choice */
    assert(set_value(generation, dialog, REP_UI_VISIBLE, 1, NULL) == 0);
    pump();
    sink_accepts = false;
    click(primary);
    assert(!lv_obj_has_flag(dialog_object, LV_OBJ_FLAG_HIDDEN)); /* dropped: stays open */
    shadow(generation, dialog, 2, 2, 0); /* and the earlier choice stays committed */
    sink_accepts = true;
    assert(roundie_ui_inject_value(generation, dialog, 1));
    pump();
    assert(sunk.payload == 1 && sunk.valid_at_post && lv_obj_has_flag(dialog_object, LV_OBJ_FLAG_HIDDEN));

    /* Edge button reports BUTTON; slider injection goes through LVGL. */
    click(edge_object);
    assert(sunk.type == REP3_EVENT_BUTTON && sunk.widget == edge && sunk.payload == REP3_ORIGIN_TOUCH);
    assert(roundie_ui_event_valid(generation, REP3_EVENT_BUTTON, edge, REP3_ORIGIN_TOUCH));
    unsigned injected = ui_status().injected;
    assert(roundie_ui_inject_value(generation, arc, 3));
    pump();
    assert(lv_arc_get_value(arc_object) == 3 && sunk.widget == arc && sunk.payload == 3);
    assert(ui_status().injected == injected + 1);
    assert(roundie_ui_inject_value(generation, arc, 50));
    pump();
    assert(lv_arc_get_value(arc_object) == 3); /* out of range: LVGL untouched */

    /* Disabled widgets neither report nor deliver. */
    assert(set_value(generation, list, REP_UI_ENABLED, 0, NULL) == 0);
    pump();
    assert(!roundie_ui_event_valid(generation, REP3_EVENT_VALUE, list, 1));
    count = sunk.count;
    touch_value(roller, 0);
    assert(sunk.count == count);

    assert(roundie_ui_destroy(generation, view) == 0);
    assert(roundie_ui_transition(generation, ROUNDIE_UI_DESTROY));
    assert(roundie_ui_retire(generation));
    ui = ui_status();
    assert(ui.widgets == 0 && ui.outstanding == 0 && ui.realized_objects == 0);
    assert(lv_screen_active() == home);
    puts("Round bridge + real LVGL: validation, geometry, shadow, stale values, dialog, injection, cleanup PASS");
}

static lv_obj_t *child(lv_obj_t *parent, unsigned index)
{
    return lv_obj_get_child(parent, (int32_t)index);
}

static void clock_widget_tests(void)
{
    uint32_t generation = 3000;
    assert(roundie_ui_open(generation, sink));
    rep_ui_widget_v2_t view_request = {0};
    view_request.base = (rep_ui_widget_t){1, sizeof(rep_ui_widget_t), REP_UI_VIEW, 0, 0, 0, 360, 360, 0, ""};
    uint32_t view = roundie_ui_create(generation, &view_request);
    rep_ui_widget_v2_t hands_request = round_widget(REP_UI_CLOCK_HANDS, view, "");
    hands_request.value = 900; /* 00:15:00 */
    rep_ui_widget_v2_t invalid = hands_request;
    invalid.base.width = 100;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = hands_request;
    invalid.value = REP_UI_CLOCK_HANDS_PERIOD;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = round_widget(REP_UI_CLOCK_HANDS, view, "12");
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid = hands_request;
    invalid.options = REP_UI_OPTION_FONT_LARGE;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid.options = REP_UI_OPTION_TAP | REP_UI_OPTION_LONG_PRESS;
    assert(roundie_ui_create(generation, &invalid) == 0);
    invalid.options = REP_UI_OPTION_SECOND_RING | REP_UI_OPTION_NO_SECONDS;
    assert(roundie_ui_create(generation, &invalid) == 0);
    uint32_t hands = roundie_ui_create(generation, &hands_request);
    assert(hands != 0 && roundie_ui_create(generation, &hands_request) == 0);

    rep_ui_widget_v2_t label_request = round_widget(REP_UI_LABEL, view, "12:34");
    label_request.base.x = 60;
    label_request.base.y = 200;
    label_request.base.width = 240;
    label_request.base.height = 60;
    label_request.options = REP_UI_OPTION_FONT_MEDIUM | REP_UI_OPTION_FONT_LARGE;
    assert(roundie_ui_create(generation, &label_request) == 0);
    label_request.options = REP_UI_OPTION_NO_SECONDS;
    assert(roundie_ui_create(generation, &label_request) == 0);
    label_request.options = REP_UI_OPTION_LONG_PRESS; /* dial only */
    assert(roundie_ui_create(generation, &label_request) == 0);
    label_request.options = REP_UI_OPTION_FONT_LARGE;
    uint32_t label = roundie_ui_create(generation, &label_request);
    assert(label != 0);
    assert(roundie_ui_transition(generation, ROUNDIE_UI_SHOW));
    lv_obj_t *root = lv_screen_active();
    lv_obj_t *scale = child(root, 0);
    lv_obj_t *text = child(root, 1);
    assert(lv_obj_check_type(scale, &lv_scale_class) && lv_obj_get_child_count(scale) == 3);
    assert(lv_obj_get_style_text_font(text, LV_PART_MAIN) == &roundie_font_48);
    shadow(generation, hands, 900, 900, 0);

    /* Minute hand at 15 minutes points right; the hour hand barely moves. */
    lv_obj_t *minute = child(scale, 1);
    lv_obj_update_layout(root);
    const lv_point_precise_t *points = lv_line_get_points(minute);
    assert(lv_line_get_point_count(minute) == 2);
    assert(points[1].x - points[0].x > 120 && points[1].y - points[0].y < 5 &&
           points[1].y - points[0].y > -5);
    assert(set_value(generation, hands, REP_UI_VALUE, REP_UI_CLOCK_HANDS_PERIOD, NULL) == -1);
    assert(set_value(generation, hands, REP_UI_VALUE, 2700, NULL) == 0); /* 00:45:00 */
    assert(set_value(generation, hands, REP_UI_TEXT, 0, "x") == -1);
    pump();
    shadow(generation, hands, 2700, 2700, 0);
    points = lv_line_get_points(minute);
    assert(points[0].x - points[1].x > 120);
    unsigned rejected = ui_status().input_rejected;
    assert(roundie_ui_inject_value(generation, hands, 10));
    pump();
    assert(ui_status().input_rejected == rejected + 1);
    shadow(generation, hands, 2700, 2700, 0); /* display only: no input */
    unsigned accepted = ui_status().input_accepted;
    send_input(scale, LV_EVENT_LONG_PRESSED); /* without the option: no event */
    assert(ui_status().input_accepted == accepted && sunk.widget != hands);

    /* Colors, including the root view; a value above 24 bits is refused. */
    assert(set_value(generation, view, REP_UI_COLOR, 0x1000000, NULL) == -1);
    assert(set_value(generation, view, REP_UI_COLOR, 0x021a0c, NULL) == 0);
    assert(set_value(generation, view, REP_UI_VISIBLE, 0, NULL) == -1);
    assert(set_value(generation, label, REP_UI_COLOR, 0x1aff80, NULL) == 0);
    assert(set_value(generation, hands, REP_UI_COLOR, 0x1aff80, NULL) == 0);
    pump();
    assert(lv_color_to_u32(lv_obj_get_style_bg_color(root, LV_PART_MAIN)) == 0xff021a0c);
    assert(lv_color_to_u32(lv_obj_get_style_text_color(text, LV_PART_MAIN)) == 0xff1aff80);
    assert(lv_color_to_u32(lv_obj_get_style_line_color(minute, LV_PART_MAIN)) == 0xff1aff80);

    /* Regression, device 0.3.48: after about 9.7 hours the watch's UI charge
     * crept past 16 KiB (about 28 B per minute) and an update failed. Updates
     * must not drift the charge; 14 hours of minutes with rendering between. */
    uint32_t charged = ui_status().lvgl_bytes;
    uint32_t pool_free = 0;
    for (unsigned passed = 0; passed < 14U * 60U; passed++) {
        char time[8];
        snprintf(time, sizeof(time), "%02u:%02u", passed / 60U % 12U, passed % 60U);
        assert(set_value(generation, hands, REP_UI_VALUE, passed * 60U % REP_UI_CLOCK_HANDS_PERIOD,
                         NULL) == 0);
        assert(set_value(generation, label, REP_UI_TEXT, 0, time) == 0);
        pump();
        TaskHandle_t saved = current_task;
        current_task = (void *)2;
        lv_refr_now(NULL);
        current_task = saved;
        if (passed == 59U) {
            pool_free = ui_status().pool_free; /* after the first hour's minutes */
        }
    }
    assert(ui_status().failed == 0 && ui_status().error == 0);
    assert(ui_status().lvgl_bytes == charged);
    assert(ui_status().pool_free >= pool_free); /* no real growth over the next 13 hours */

    /* The dial passes touches through. */
    lv_point_t centre = {180, 120};
    lv_obj_t *found = lv_indev_search_obj(root, &centre);
    assert(found != scale && found != minute);
    assert(roundie_ui_destroy(generation, view) == 0);
    assert(roundie_ui_transition(generation, ROUNDIE_UI_DESTROY));
    assert(roundie_ui_retire(generation));
    assert(ui_status().outstanding == 0 && ui_status().realized_objects == 0);
    puts("Clock hands, styled labels and colors + real LVGL: validation, needles, shadow, pass-through PASS");
}

/* Every generated font has the Polish letters, ASCII and an LVGL symbol. */
static void font_tests(void)
{
    static const uint32_t letters[] = {
        0xD3, 0xF3, 0x104, 0x105, 0x106, 0x107, 0x118, 0x119, 0x141,
        0x142, 0x143, 0x144, 0x15A, 0x15B, 0x179, 0x17A, 0x17B, 0x17C,
    };
    const lv_font_t *fonts[] = {&roundie_font_14, &roundie_font_28, &roundie_font_48};
    assert(LV_FONT_DEFAULT == &roundie_font_14);
    for (size_t font = 0; font < sizeof(fonts) / sizeof(fonts[0]); font++) {
        lv_font_glyph_dsc_t glyph;
        for (size_t letter = 0; letter < sizeof(letters) / sizeof(letters[0]); letter++) {
            assert(lv_font_get_glyph_dsc(fonts[font], &glyph, letters[letter], 0));
            assert(glyph.box_w > 0);
        }
        assert(lv_font_get_glyph_dsc(fonts[font], &glyph, 'A', 0));
        assert(lv_font_get_glyph_dsc(fonts[font], &glyph, 0xF00C, 0)); /* LV_SYMBOL_OK */
        assert(!lv_font_get_glyph_dsc(fonts[font], &glyph, 0x0416, 0)); /* Cyrillic: absent */
    }
}

int main(void)
{
    lv_init();
    lv_display_t *display = lv_display_create(360, 360);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_buffers(display, pixels, NULL, sizeof(pixels), LV_DISPLAY_RENDER_MODE_PARTIAL);
    home = lv_screen_active();
    current_task = (void *)2;
    roundie_ui_gui_bind();
    current_task = (void *)1;
    font_tests();
    bridge_tests();
    clock_widget_tests();
    lv_deinit();
    return 0;
}
