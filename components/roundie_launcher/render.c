#include "private.h"
#include <stdio.h>
#include <inttypes.h>
#include <math.h>
#include <string.h>
#include "roundie_platform.h"
#include "lvgl.h"
#include "roundie_app_ui.h"
#include "roundie_watchface.h"
#include "roundie_elf_input.h"
#include "roundie_elf_draw.h"
#include "roundie_elf_deadline.h"
#include <stdatomic.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_async_memcpy.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#endif

static roundie_thread_t gui_task;
static lv_obj_t *screen;
static lv_obj_t *title;
static lv_obj_t *list;
static lv_obj_t *message;
static lv_obj_t *retry;
static lv_obj_t *edge;      /* left-edge swipe zone on the top layer */
static lv_obj_t *bottom;    /* bottom-edge swipe zone on the top layer, home only */
static lv_obj_t *exit_pill; /* swipe feedback, then "Zamykanie..." */
static lv_obj_t *top;       /* top-edge swipe zone on the top layer, home only */
static lv_obj_t *quick;     /* quick settings panel on the top layer */
static lv_obj_t *surface;   /* the running application's view: ABI 4 input */
static lv_obj_t *view;      /* ABI 4 draw: the presented frames, on surface */
static uint8_t *view_pixels; /* view's RGB565 buffer (PSRAM: over the internal threshold) */
static lv_obj_t *quick_battery;
static lv_obj_t *quick_brightness;
static const roundie_launcher_quick_t *quick_actions;
static bool (*microphone_allowed)(bool toggle); /* NULL: no microphone */
static bool (*microphone_recording)(void);
static lv_obj_t *quick_microphone;      /* its button's text */
static lv_obj_t *recording_indicator;   /* on the top layer while recording */
static bool (*network_enabled)(bool toggle); /* NULL: no Wi-Fi */
static lv_obj_t *quick_network;              /* its button's text */

void roundie_launcher_gui_set_microphone(bool (*allowed)(bool toggle), bool (*recording)(void))
{
    microphone_allowed = allowed;
    microphone_recording = recording;
}

void roundie_launcher_gui_set_network(bool (*enabled)(bool toggle))
{
    network_enabled = enabled;
}

/* The two switches share the fourth row, so their labels take two lines. */
static void quick_show_network(bool enabled)
{
    lv_label_set_text(quick_network, enabled ? "Wi-Fi\nwł." : "Wi-Fi\nwył.");
}

/* Off is claimed only once the capture path is released. */
static void quick_show_microphone(bool allowed)
{
    bool recording = microphone_recording != NULL && microphone_recording();
    const char *text = allowed ? "Mikrofon\nwł." : recording ? "Mikrofon\nczekaj" : "Mikrofon\nwył.";
    if (strcmp(lv_label_get_text(quick_microphone), text) != 0) {
        lv_label_set_text(quick_microphone, text);
    }
}

/* The recording indicator: a red pill at the top, above applications, system
 * controls and notifications; nothing an application can hide or cover. */
static void recording_pump(void)
{
    if (microphone_allowed != NULL && quick != NULL && !lv_obj_has_flag(quick, LV_OBJ_FLAG_HIDDEN)) {
        quick_show_microphone(microphone_allowed(false));
    }
    bool recording = microphone_recording != NULL && microphone_recording();
    if (!recording) {
        if (recording_indicator != NULL) {
            lv_obj_delete(recording_indicator);
            recording_indicator = NULL;
        }
        return;
    }
    if (recording_indicator == NULL) {
        recording_indicator = lv_label_create(lv_layer_top());
        if (recording_indicator == NULL) {
            return;
        }
        lv_label_set_text(recording_indicator, "MIKROFON");
        lv_obj_set_style_text_color(recording_indicator, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_bg_color(recording_indicator, lv_color_hex(0xd00000), 0);
        lv_obj_set_style_bg_opa(recording_indicator, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(recording_indicator, 8, 0);
        lv_obj_set_style_radius(recording_indicator, 8, 0);
        lv_obj_align(recording_indicator, LV_ALIGN_TOP_MID, 0, 6);
    }
    if (lv_obj_get_index(recording_indicator) != (int32_t)lv_obj_get_child_count(lv_layer_top()) - 1) {
        lv_obj_move_foreground(recording_indicator);
    }
}
static lv_obj_t *spinner;
static bool spinner_wanted;
static bool spinner_running;
static lv_obj_t *result_value;
static lv_obj_t *result_detail;
static lv_obj_t *back_button;
static lv_obj_t *list_title;   /* header that scrolls with the list */
static lv_obj_t *list_message;
static lv_obj_t *rows[ROUNDIE_PACKAGES_MAX];
static lv_obj_t *names[ROUNDIE_PACKAGES_MAX];
static lv_obj_t *versions[ROUNDIE_PACKAGES_MAX];
static roundie_launcher_status_t model;
static uint32_t painted_revision;
static uint32_t painted_list_revision; /* list scrolled to the top for it */
static roundie_navigation_t painted_state = ROUNDIE_NAV_WAITING;
static bool disabled;
static uint32_t create_time;
static int64_t painted_change;
static uint32_t painted_generation;
static bool creation_failed;
static uint32_t failed_revision;
static lv_point_t swipe_start;
static bool swipe_armed;

/* System navigation (docs/system-navigation.md). A swipe to the right that
 * starts in a strip along the left edge closes an application, or goes home
 * from the list. The strip lies below the 60 px top safe area and within the
 * round panel. On the home application, a swipe up that starts in a strip
 * along the bottom edge opens the list instead, and a swipe down from a strip
 * along the top edge opens quick settings. */
#define EDGE_Y 70
#define EDGE_WIDTH 44
#define EDGE_HEIGHT 220
#define BOTTOM_X 90
#define BOTTOM_Y 296
#define BOTTOM_WIDTH 180
#define BOTTOM_HEIGHT 64
#define TOP_HEIGHT 64 /* x as the bottom strip, y=0..63 */
#define QUICK_BUTTON_WIDTH 200
#define QUICK_BUTTON_HEIGHT 48
#define QUICK_SWITCH_WIDTH 104
#define QUICK_SWITCH_GAP 8
#define SWIPE_DISTANCE 80 /* travel that accepts, at least twice the cross travel */
#define PILL_WIDTH 120
#define PILL_HEIGHT 44
#define PILL_IDLE 0x3a4452
#define PILL_ARMED 0xc0392b /* closes */
#define PILL_GO 0x2f6fd0    /* navigates */
#define SWIPE_LEFT_EDGE 0U
#define SWIPE_BOTTOM_EDGE 1U
#define SWIPE_TOP_EDGE 2U
#define SWIPE_QUICK_PANEL 3U /* up on the open panel: close it */

/* Transforming list (docs/system-navigation.md): the list scrolls over the
 * whole round screen. A row narrows to fit the circle at its outer edge and
 * fades out between FADE_START and the screen edge. */
#define LIST_FIRST_ROW 100
#define ROW_STEP 82
#define ROW_HEIGHT 76
#define ROW_WIDTH 250
#define ROW_MIN_WIDTH 150
#define ROW_MARGIN 10      /* from the circle, on each side */
#define LIST_END_SPACE 120 /* lets the last item scroll up from the bottom edge */
#define FADE_START 110     /* distance of an item's centre from the screen centre */
#define SCREEN_RADIUS ROUNDIE_UI_CENTER

/* E5b.1: the spinner animates only while it is shown on the active screen.
 * Hidden, or behind the watch face, its animation would keep LVGL's timer
 * due every refresh period on a static display. */
static void spinner_update(void)
{
    if (spinner == NULL) {
        return;
    }
    bool run = spinner_wanted && lv_screen_active() == screen;
    if (run && !spinner_running) {
        lv_spinner_set_anim_duration(spinner, lv_spinner_get_anim_duration(spinner));
    } else if (!run && spinner_running) {
        lv_anim_delete(spinner, NULL);
    }
    spinner_running = run;
}

static void spinner_show(bool shown)
{
    if (spinner == NULL) {
        spinner_wanted = false;
        return;
    }
    if (shown) {
        lv_obj_remove_flag(spinner, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN);
    }
    spinner_wanted = shown;
    spinner_update();
}

static void spinner_screen_event(lv_event_t *event)
{
    (void)event;
    spinner_update();
}

/* E5b.2: a clean of the launcher screen (the runtime Safe Mode switch,
 * main.c) deletes the spinner but keeps the screen's SCREEN_LOADED and
 * SCREEN_UNLOADED handlers above; they must not reach the freed spinner. */
static void spinner_deleted(lv_event_t *event)
{
    (void)event;
    spinner = NULL;
    spinner_wanted = false;
    spinner_running = false;
}

static uint32_t elapsed_us(int64_t later, int64_t earlier)
{
    if (later <= earlier) {
        return 0;
    }
    uint64_t elapsed = (uint64_t)(later - earlier);
    return elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
}

static void reset_input(void)
{
    lv_indev_t *input = NULL;
    while ((input = lv_indev_get_next(input)) != NULL) {
        lv_indev_reset(input, NULL);
        lv_indev_wait_release(input);
    }
}

static void selected(lv_event_t *event)
{
    unsigned index = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (index < model.count && !disabled) {
        /* The callee copies ID before this callback returns. model changes
         * only on this GUI task, and its revision accompanies the selection. */
        roundie_launcher_select(model.entries[index].id, model.revision, 1);
    }
}

/* Travel along the swipe direction: right from the left edge, up from the bottom. */
static int32_t swipe_travel(uint32_t kind, const lv_point_t *point)
{
    if (kind == SWIPE_BOTTOM_EDGE || kind == SWIPE_QUICK_PANEL) {
        return swipe_start.y - point->y;
    }
    if (kind == SWIPE_TOP_EDGE) {
        return point->y - swipe_start.y;
    }
    return point->x - swipe_start.x;
}

static bool swipe_accepts(uint32_t kind, const lv_point_t *point)
{
    int32_t travel = swipe_travel(kind, point);
    int32_t cross = kind == SWIPE_LEFT_EDGE ? point->y - swipe_start.y : point->x - swipe_start.x;
    if (cross < 0) {
        cross = -cross;
    }
    return travel >= SWIPE_DISTANCE && travel >= 2 * cross;
}

/* Moves the pill in from the edge with the finger; coloured once a release
 * would act: red to close the application, blue to navigate. */
static void swipe_feedback(uint32_t kind, const lv_point_t *point)
{
    if (kind == SWIPE_QUICK_PANEL) {
        return; /* the panel itself is the feedback */
    }
    int32_t travel = swipe_travel(kind, point);
    if (travel < 0) {
        travel = 0;
    }
    if (travel > PILL_WIDTH + 20) {
        travel = PILL_WIDTH + 20;
    }
    if (kind == SWIPE_BOTTOM_EDGE) {
        lv_obj_set_pos(exit_pill, ROUNDIE_UI_CENTER - PILL_WIDTH / 2, ROUNDIE_UI_HEIGHT - travel);
    } else if (kind == SWIPE_TOP_EDGE) {
        lv_obj_set_pos(exit_pill, ROUNDIE_UI_CENTER - PILL_WIDTH / 2, travel - PILL_HEIGHT);
    } else {
        int32_t y = point->y - PILL_HEIGHT / 2;
        if (y < EDGE_Y) {
            y = EDGE_Y;
        }
        if (y > EDGE_Y + EDGE_HEIGHT - PILL_HEIGHT) {
            y = EDGE_Y + EDGE_HEIGHT - PILL_HEIGHT;
        }
        lv_obj_set_pos(exit_pill, travel - PILL_WIDTH, y);
    }
    bool closes = kind == SWIPE_LEFT_EDGE && model.state != ROUNDIE_NAV_LIST;
    uint32_t armed = closes ? PILL_ARMED : PILL_GO;
    lv_obj_set_style_bg_color(exit_pill, lv_color_hex(swipe_accepts(kind, point) ? armed : PILL_IDLE), 0);
    lv_obj_remove_flag(exit_pill, LV_OBJ_FLAG_HIDDEN);
}

/* The battery line follows the system worker's sample while the panel is
 * open (USB plugged or unplugged, the charge changing): re-read at most once
 * per QUICK_BATTERY_PERIOD_US, and the label is set only when the text
 * changes. */
#define QUICK_BATTERY_PERIOD_US 1000000
static int64_t quick_battery_read_us;
static bool quick_battery_known;
static bool quick_battery_valid;
static uint8_t quick_battery_percent;
static bool quick_battery_charging;

static void quick_update_battery(bool force)
{
    int64_t now = roundie_time_us();
    if (!force && now - quick_battery_read_us < QUICK_BATTERY_PERIOD_US) {
        return;
    }
    quick_battery_read_us = now;
    uint8_t percent = 0;
    bool charging = false;
    bool valid = quick_actions->battery(&percent, &charging);
    bool same = quick_battery_known && valid == quick_battery_valid &&
        (!valid || (percent == quick_battery_percent && charging == quick_battery_charging));
    if (same && !force) {
        return;
    }
    quick_battery_known = true;
    quick_battery_valid = valid;
    quick_battery_percent = percent;
    quick_battery_charging = charging;
    if (valid) {
        lv_label_set_text_fmt(quick_battery, "Bateria %u%%%s", percent, charging ? " • ładuje" : "");
    } else {
        lv_label_set_text(quick_battery, "Bateria: brak odczytu");
    }
}

static void quick_show(bool shown)
{
    if (!shown) {
        lv_obj_add_flag(quick, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    quick_update_battery(true);
    lv_label_set_text_fmt(quick_brightness, "Jasność %u%%", quick_actions->brightness(false));
    lv_obj_t *microphone = lv_obj_get_parent(quick_microphone);
    if (microphone_allowed != NULL) {
        quick_show_microphone(microphone_allowed(false));
        lv_obj_remove_flag(microphone, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(microphone, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_t *network = lv_obj_get_parent(quick_network);
    if (network_enabled != NULL) {
        quick_show_network(network_enabled(false));
        lv_obj_remove_flag(network, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(network, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(quick, LV_OBJ_FLAG_HIDDEN);
}

static void quick_clicked(lv_event_t *event)
{
    unsigned index = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (disabled || quick_actions == NULL) {
        return;
    }
    if (index == 0) {
        lv_label_set_text_fmt(quick_brightness, "Jasność %u%%", quick_actions->brightness(true));
        return;
    }
    if (index == 3) {
        if (microphone_allowed != NULL) {
            quick_show_microphone(microphone_allowed(true));
        }
        return;
    }
    if (index == 4) {
        if (network_enabled != NULL) {
            quick_show_network(network_enabled(true));
        }
        return;
    }
    quick_show(false);
    if (index == 1) {
        quick_actions->screen_off();
    } else {
        quick_actions->sleep();
    }
}

static void swipe_released(uint32_t kind)
{
    bool running = model.state == ROUNDIE_NAV_ACTIVE || model.state == ROUNDIE_NAV_LOADING;
    if (kind == SWIPE_QUICK_PANEL) {
        quick_show(false);
    } else if (kind == SWIPE_TOP_EDGE) {
        if (((running && model.home_active) || model.state == ROUNDIE_NAV_HOME) && quick_actions != NULL) {
            quick_show(true);
        }
    } else if (kind == SWIPE_LEFT_EDGE && (model.state == ROUNDIE_NAV_LIST || model.state == ROUNDIE_NAV_ERROR)) {
        roundie_launcher_home();
    } else if (kind == SWIPE_BOTTOM_EDGE && model.state == ROUNDIE_NAV_HOME) {
        roundie_launcher_open_list();
    } else if (running && (kind == SWIPE_BOTTOM_EDGE) == model.home_active) {
        roundie_launcher_exit(model.generation); /* home's exit shows the list */
    }
}

static void edge_swiped(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *input = lv_indev_active();
    uint32_t kind = (uint32_t)(uintptr_t)lv_event_get_user_data(event);
    bool running = model.state == ROUNDIE_NAV_ACTIVE || model.state == ROUNDIE_NAV_LOADING;
    bool navigable = running || model.state == ROUNDIE_NAV_LIST || model.state == ROUNDIE_NAV_HOME ||
        (model.home_face && model.state == ROUNDIE_NAV_ERROR);
    if (disabled || !navigable) {
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) {
        swipe_armed = false;
        lv_obj_add_flag(exit_pill, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (input == NULL) {
        return;
    }
    lv_point_t point;
    lv_indev_get_point(input, &point);
    if (code == LV_EVENT_PRESSED) {
        swipe_start = point;
        swipe_armed = true;
        lv_label_set_text(lv_obj_get_child(exit_pill, 0), kind == SWIPE_TOP_EDGE ? LV_SYMBOL_SETTINGS " Ustawienia" :
            kind == SWIPE_BOTTOM_EDGE ? LV_SYMBOL_LIST " Aplikacje" :
            !running ? LV_SYMBOL_HOME " Zegarek" : LV_SYMBOL_CLOSE " Zamknij");
        swipe_feedback(kind, &point);
    } else if (code == LV_EVENT_PRESSING && swipe_armed) {
        swipe_feedback(kind, &point);
    } else if (code == LV_EVENT_RELEASED && swipe_armed) {
        swipe_armed = false;
        lv_obj_add_flag(exit_pill, LV_OBJ_FLAG_HIDDEN);
        if (swipe_accepts(kind, &point)) {
            swipe_released(kind);
        }
    }
}

/* The view of a running application (docs/device-services.md section 12.4).
 * The edge strips lie on the top layer, so a system gesture never reaches it;
 * a gesture LVGL takes away (PRESS_LOST) ends with CANCEL. */
static void surface_touched(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *indev = lv_indev_active();
    if (code == LV_EVENT_PRESS_LOST) {
        roundie_elf_input4_cancel();
        return;
    }
    if (indev == NULL || (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED)) {
        return;
    }
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    roundie_elf_input4_pointer(code != LV_EVENT_RELEASED, point.x, point.y);
}

#define VIEW_STRIDE (ROUNDIE_UI_WIDTH * 2)

static roundie_launcher_exp_t exp_counters;

roundie_launcher_exp_t roundie_launcher_exp_counters(void)
{
    return exp_counters;
}

static bool (*_Atomic view_wake_from_isr)(void); /* roundie_launcher_set_gui_wake_from_isr() */

void roundie_launcher_set_gui_wake_from_isr(bool (*wake)(void))
{
    atomic_store(&view_wake_from_isr, wake);
}

#ifdef ESP_PLATFORM
/* ABI 4 draw: a submitted band of whole rows is copied into the view by GDMA
 * (PSRAM to PSRAM), so the GUI task does not run the copy itself. The frame
 * stays the system's (hold and no FRAME_DONE) until the copy completes; the
 * GUI then invalidates the rectangle and reports it. LVGL may redraw the view
 * while the copy runs: that refresh can show part of the new frame, and the
 * invalidation after it shows the whole. Other rectangles use memcpy. */
#define VIEW_ALIGNMENT 64U  /* view buffer: a multiple of the GDMA burst and cache line */
#define VIEW_DMA_BURST 16U  /* a row (720 B) is a multiple: PSRAM RX needs aligned bursts */
#define VIEW_DMA_WAIT_TICKS pdMS_TO_TICKS(1000) /* 100 ticks at 100 Hz */
static const char *VIEW_TAG = "launcher";
static async_memcpy_handle_t view_copier;
static bool view_copier_failed;
static bool view_copying;           /* GUI: a GDMA copy of view_frame was started */
static atomic_bool view_copied;     /* GDMA interrupt: that copy completed */
static roundie_elf_draw_frame_t view_frame;
static int64_t view_copy_started;
/* GUI time spent presenting frames (copy or GDMA start), logged per view. */
static uint32_t view_presents;
static uint32_t view_dma_presents;
static uint32_t view_block_max_us;
static uint64_t view_block_sum_us;
static int view_checked; /* first GDMA copy of a view compared with its source: 0 not yet, 1 equal, -1 differs */
#if CONFIG_ROUNDIE_EXP_VIEW_HOLD
static SemaphoreHandle_t view_done; /* given by the GDMA interrupt */
#endif
#if CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
/* view_pixels is what LVGL reads; a frame is written into view_back, which
 * differs from it only in the rectangle of the last presented frame. */
static uint8_t *view_back;
static lv_area_t view_stale; /* that rectangle; empty when x2 < x1 */
#endif

/* The buffer the next frame is written into. */
static uint8_t *view_target(void)
{
#if CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
    if (view_back != NULL) {
        return view_back;
    }
#endif
    return view_pixels;
}

/* Before a frame is written: brings view_back up to date outside it. */
static void view_prepare(const roundie_elf_draw_frame_t *frame)
{
#if CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
    if (view_back == NULL || view_stale.x2 < view_stale.x1) {
        return;
    }
    if (view_stale.x1 >= frame->x && view_stale.y1 >= frame->y && view_stale.x2 < frame->x + frame->width &&
        view_stale.y2 < frame->y + frame->height) {
        return; /* the frame overwrites all of it */
    }
    size_t length = (size_t)(view_stale.x2 - view_stale.x1 + 1) * 2U;
    for (int32_t y = view_stale.y1; y <= view_stale.y2; y++) {
        size_t offset = (size_t)y * VIEW_STRIDE + (size_t)view_stale.x1 * 2U;
        memcpy(view_back + offset, view_pixels + offset, length);
    }
#else
    (void)frame;
#endif
}

/* A frame is complete in view_target(): show it. */
static void view_publish(const roundie_elf_draw_frame_t *frame)
{
    lv_area_t area = {frame->x, frame->y, frame->x + frame->width - 1, frame->y + frame->height - 1};
    exp_counters.presents++;
#if CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
    if (view_back != NULL && view != NULL) {
        uint8_t *front = view_back;
        view_back = view_pixels;
        view_pixels = front;
        view_stale = area;
        /* The canvas keeps its size and object; only its memory changes, so
         * that only the frame's rectangle is invalidated. */
        lv_draw_buf_t *buffer = lv_canvas_get_draw_buf(view);
        buffer->data = front;
        buffer->unaligned_data = front; /* no image cache: LV_CACHE_DEF_SIZE is 0 */
    }
#endif
    if (view != NULL) {
        lv_obj_invalidate_area(view, &area);
    }
}

static void view_block(int64_t started)
{
    uint32_t spent = elapsed_us(roundie_time_us(), started);
    view_presents++;
    view_block_sum_us += spent;
    if (spent > view_block_max_us) {
        view_block_max_us = spent;
    }
}

static bool view_copy_complete(async_memcpy_handle_t copier, async_memcpy_event_t *event, void *context)
{
    (void)copier;
    (void)event;
    (void)context;
    atomic_store(&view_copied, true);
#if CONFIG_ROUNDIE_EXP_VIEW_HOLD
    BaseType_t woken = pdFALSE;
    (void)xSemaphoreGiveFromISR(view_done, &woken);
    if (woken == pdTRUE) {
        return true;
    }
#endif
    bool (*wake)(void) = atomic_load(&view_wake_from_isr);
    return wake != NULL && wake();
}

static bool view_copy_start(const roundie_elf_draw_frame_t *frame, int64_t started)
{
    if (frame->x != 0 || frame->width != ROUNDIE_UI_WIDTH || frame->stride != VIEW_STRIDE ||
        atomic_load(&view_wake_from_isr) == NULL) {
        return false;
    }
    size_t offset = (size_t)frame->y * VIEW_STRIDE;
    size_t length = (size_t)frame->height * VIEW_STRIDE;
    const uint8_t *source = frame->pixels + offset;
    if (((uintptr_t)source % VIEW_DMA_BURST) != 0 || (length % VIEW_DMA_BURST) != 0) {
        return false;
    }
    if (view_copier == NULL && !view_copier_failed) {
        async_memcpy_config_t config = ASYNC_MEMCPY_DEFAULT_CONFIG();
        config.backlog = 1;
        config.dma_burst_size = VIEW_DMA_BURST;
        esp_err_t error = esp_async_memcpy_install_gdma_ahb(&config, &view_copier);
        if (error != ESP_OK) {
            view_copier = NULL;
            view_copier_failed = true;
            ESP_LOGE(VIEW_TAG, "view copy GDMA install: %s; memcpy instead", esp_err_to_name(error));
        }
    }
    if (view_copier == NULL) {
        return false;
    }
#if CONFIG_ROUNDIE_EXP_VIEW_HOLD
    if (view_done == NULL && (view_done = xSemaphoreCreateBinary()) == NULL) {
        return false;
    }
    (void)xSemaphoreTake(view_done, 0);
#endif
    view_frame = *frame;
    view_copy_started = started;
    atomic_store(&view_copied, false);
    view_copying = true;
    esp_err_t error = esp_async_memcpy(view_copier, view_target() + offset, (void *)source, length, view_copy_complete,
                                       NULL);
    if (error != ESP_OK) {
        view_copying = false;
        ESP_LOGE(VIEW_TAG, "view copy GDMA start: %s; memcpy instead", esp_err_to_name(error));
        return false;
    }
    return true;
}

/* GUI: after view_copied; the view still exists. */
static void view_copy_finish(void)
{
    view_copying = false;
    if (view_checked == 0 && view_pixels != NULL && atomic_load(&view_copied)) {
        /* Once per view: the copy as the CPU reads it (cache coherence check). */
        size_t offset = (size_t)view_frame.y * VIEW_STRIDE;
        size_t length = (size_t)view_frame.height * VIEW_STRIDE;
        view_checked = memcmp(view_target() + offset, view_frame.pixels + offset, length) == 0 ? 1 : -1;
        if (view_checked < 0) {
            ESP_LOGE(VIEW_TAG, "view copy GDMA: the view differs from the frame");
        }
    }
    view_publish(&view_frame);
    roundie_elf_draw4_done(&view_frame, elapsed_us(roundie_time_us(), view_copy_started));
}
#endif

void roundie_launcher_exp_render_start(void)
{
#ifdef ESP_PLATFORM
    if (view_copying && !atomic_load(&view_copied)) {
        exp_counters.render_overlaps++;
    }
#endif
}

/* The system notification of a fired deadline (section 12.11): above the
 * application and every system control, until the user acknowledges it. */
static lv_obj_t *alarm_panel;
static lv_obj_t *alarm_text;
static roundie_deadline_record_t alarm_record;
static lv_obj_t *label(lv_obj_t *parent, int width, int x, int y);

static void alarm_hide(void)
{
    if (alarm_panel != NULL) {
        lv_obj_delete(alarm_panel);
        alarm_panel = NULL;
        alarm_text = NULL;
    }
}

static void alarm_clicked(lv_event_t *event)
{
    (void)event;
    roundie_elf_deadline4_acknowledge(&alarm_record);
    lv_obj_add_flag(alarm_panel, LV_OBJ_FLAG_HIDDEN);
}

static void alarm_pump(void)
{
    static roundie_deadline_record_t due;
    bool fired_now = false;
    if (!roundie_elf_deadline4_poll(&due, &fired_now)) {
        alarm_hide();
        return;
    }
    if (alarm_panel == NULL) {
        alarm_panel = lv_obj_create(lv_layer_top());
        if (alarm_panel == NULL) {
            return;
        }
        lv_obj_remove_style_all(alarm_panel);
        lv_obj_set_size(alarm_panel, ROUNDIE_UI_WIDTH, ROUNDIE_UI_HEIGHT);
        lv_obj_set_style_bg_color(alarm_panel, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(alarm_panel, LV_OPA_COVER, 0);
        lv_obj_add_flag(alarm_panel, LV_OBJ_FLAG_CLICKABLE);
        alarm_text = label(alarm_panel, 280, 40, 110);
        lv_obj_t *button = lv_button_create(alarm_panel);
        if (alarm_text == NULL || button == NULL) {
            alarm_hide();
            return;
        }
        lv_obj_set_style_text_align(alarm_text, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_size(button, 140, 60);
        lv_obj_align(button, LV_ALIGN_BOTTOM_MID, 0, -60);
        lv_obj_t *caption = lv_label_create(button);
        if (caption != NULL) {
            lv_label_set_text(caption, "OK");
            lv_obj_center(caption);
        }
        lv_obj_add_event_cb(button, alarm_clicked, LV_EVENT_CLICKED, NULL);
    }
    if (lv_obj_has_flag(alarm_panel, LV_OBJ_FLAG_HIDDEN) || memcmp(&alarm_record, &due, sizeof(due)) != 0 ||
        lv_label_get_text(alarm_text)[0] == '\0' || fired_now) {
        alarm_record = due;
        lv_label_set_text_fmt(alarm_text, "Termin minął\n%s\n%.*s", due.package, (int)due.key_length, due.key);
        lv_obj_remove_flag(alarm_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(alarm_panel);
    }
}

static void view_delete(void)
{
#ifdef ESP_PLATFORM
    if (view_copying) {
        /* GDMA writes view_pixels and reads the frame: neither goes before it ends. */
        for (uint32_t waited = 0; waited < VIEW_DMA_WAIT_TICKS && !atomic_load(&view_copied); waited++) {
            vTaskDelay(1);
        }
        if (!atomic_load(&view_copied)) {
            ESP_LOGE(VIEW_TAG, "view copy GDMA did not complete; view buffer kept");
#if CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
            view_back = NULL;
#endif
            view_pixels = NULL; /* never freed under the DMA */
        }
        view_copy_finish();
    }
    if (view_presents != 0) {
        ESP_LOGI(VIEW_TAG, "view presents=%" PRIu32 " gdma=%" PRIu32 " checked=%d gui_us_avg=%" PRIu32
                 " gui_us_max=%" PRIu32, view_presents, view_dma_presents, view_checked,
                 (uint32_t)(view_block_sum_us / view_presents), view_block_max_us);
    }
    view_checked = 0;
    view_presents = 0;
    view_dma_presents = 0;
    view_block_max_us = 0;
    view_block_sum_us = 0;
#endif
    if (view != NULL) {
        exp_counters.views++;
        lv_obj_delete(view);
        view = NULL;
    }
    free(view_pixels);
    view_pixels = NULL;
#if defined(ESP_PLATFORM) && CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
    free(view_back);
    view_back = NULL;
#endif
}

/* ABI 4 draw: copies the submitted rectangle into the view. The view keeps
 * the rest, so a partial submit updates only its rectangle. */
static void view_present(void)
{
#ifdef ESP_PLATFORM
    if (view_copying) {
        if (!atomic_load(&view_copied)) {
            return;
        }
        view_copy_finish();
    }
#endif
    roundie_elf_draw_frame_t frame;
    if (!roundie_elf_draw4_take(&frame)) {
        return;
    }
    int64_t started = roundie_time_us();
    if (frame.widget != 0) {
        /* A canvas in an ABI 4 ui CANVAS widget; dropped if that is gone. */
        (void)roundie_ui_render_canvas(frame.instance, frame.widget, frame.pixels, frame.stride, frame.x, frame.y,
                                       frame.width, frame.height);
        roundie_elf_draw4_done(&frame, elapsed_us(roundie_time_us(), started));
        return;
    }
    if (view == NULL) {
#ifdef ESP_PLATFORM
        view_pixels = heap_caps_aligned_calloc(VIEW_ALIGNMENT, ROUNDIE_UI_HEIGHT, VIEW_STRIDE,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        view_pixels = calloc(ROUNDIE_UI_HEIGHT, VIEW_STRIDE);
#endif
        view = view_pixels != NULL ? lv_canvas_create(surface) : NULL;
        if (view == NULL) {
            view_delete();
        } else {
            lv_canvas_set_buffer(view, view_pixels, ROUNDIE_UI_WIDTH, ROUNDIE_UI_HEIGHT, LV_COLOR_FORMAT_RGB565);
            lv_obj_set_pos(view, 0, 0);
            lv_obj_remove_flag(view, LV_OBJ_FLAG_CLICKABLE);
#if defined(ESP_PLATFORM) && CONFIG_ROUNDIE_EXP_VIEW_DOUBLE
            view_back = heap_caps_aligned_calloc(VIEW_ALIGNMENT, ROUNDIE_UI_HEIGHT, VIEW_STRIDE,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            view_stale = (lv_area_t){0, 0, -1, -1};
            if (view_back == NULL) {
                ESP_LOGE(VIEW_TAG, "no memory for the second view buffer");
            }
#endif
        }
    }
    if (view != NULL && frame.x + frame.width <= ROUNDIE_UI_WIDTH && frame.y + frame.height <= ROUNDIE_UI_HEIGHT) {
#ifdef ESP_PLATFORM
        view_prepare(&frame);
        if (view_copy_start(&frame, started)) {
            view_dma_presents++;
#if CONFIG_ROUNDIE_EXP_VIEW_HOLD
            /* No render while the copy runs; the next frame is taken in the
             * next pass, after this one's render. */
            (void)xSemaphoreTake(view_done, pdMS_TO_TICKS(1000));
            if (atomic_load(&view_copied)) {
                view_copy_finish();
            }
#endif
            view_block(started);
            return;
        }
        uint8_t *target = view_target();
#else
        uint8_t *target = view_pixels;
#endif
        for (uint32_t row = 0; row < frame.height; row++) {
            uint32_t y = (uint32_t)frame.y + row;
            memcpy(target + y * VIEW_STRIDE + (uint32_t)frame.x * 2U,
                   frame.pixels + y * frame.stride + (uint32_t)frame.x * 2U, (size_t)frame.width * 2U);
        }
#ifdef ESP_PLATFORM
        view_publish(&frame);
        view_block(started);
#else
        lv_area_t area = {frame.x, frame.y, frame.x + frame.width - 1, frame.y + frame.height - 1};
        lv_obj_invalidate_area(view, &area);
#endif
    }
    roundie_elf_draw4_done(&frame, elapsed_us(roundie_time_us(), started));
}

static void refresh_clicked(lv_event_t *event)
{
    (void)event;
    if (!disabled) {
        roundie_launcher_refresh();
    }
}

/* Width that fits the circle at a distance from the screen centre. */
static int32_t list_width(int32_t outer)
{
    int32_t width = ROW_MIN_WIDTH;
    if (outer < SCREEN_RADIUS) {
        float half = sqrtf((float)(SCREEN_RADIUS * SCREEN_RADIUS - outer * outer));
        width = 2 * ((int32_t)half - ROW_MARGIN);
    }
    if (width < ROW_MIN_WIDTH) {
        width = ROW_MIN_WIDTH;
    }
    if (width > ROW_WIDTH) {
        width = ROW_WIDTH;
    }
    return width;
}

/* Shapes the visible items by their position on the screen. */
static void list_transform(void)
{
    for (uint32_t i = 0; i < lv_obj_get_child_count(list); i++) {
        lv_obj_t *item = lv_obj_get_child(list, (int32_t)i);
        if (lv_obj_has_flag(item, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        lv_area_t area;
        lv_obj_get_coords(item, &area);
        int32_t distance = (area.y1 + area.y2) / 2 - SCREEN_RADIUS;
        if (distance < 0) {
            distance = -distance;
        }
        lv_opa_t opa = LV_OPA_COVER;
        if (distance >= SCREEN_RADIUS) {
            opa = LV_OPA_TRANSP;
        } else if (distance > FADE_START) {
            opa = (lv_opa_t)(LV_OPA_COVER * (SCREEN_RADIUS - distance) / (SCREEN_RADIUS - FADE_START));
        }
        if (lv_obj_get_style_opa(item, LV_PART_MAIN) != opa) {
            lv_obj_set_style_opa(item, opa, 0);
        }
        if (lv_obj_check_type(item, &lv_button_class) && item != retry) {
            int32_t width = list_width(distance + lv_area_get_height(&area) / 2);
            if (lv_obj_get_width(item) != width) {
                lv_obj_set_width(item, width);
                lv_obj_set_x(item, SCREEN_RADIUS - width / 2);
            }
        }
    }
}

static void list_scrolled(lv_event_t *event)
{
    (void)event;
    list_transform();
}

static void back_clicked(lv_event_t *event)
{
    (void)event;
    if (!disabled) {
        roundie_launcher_back(model.result_request);
    }
}

static lv_obj_t *label(lv_obj_t *parent, int width, int x, int y)
{
    lv_obj_t *object = lv_label_create(parent);
    if (object != NULL) {
        lv_obj_set_width(object, width);
        lv_obj_set_pos(object, x, y);
        lv_obj_set_style_text_color(object, lv_color_hex(0xffffff), 0);
        lv_label_set_long_mode(object, LV_LABEL_LONG_DOT);
    }
    return object;
}

static bool create(void)
{
    int64_t started = roundie_time_us();
    lv_mem_monitor_t memory;
    lv_mem_monitor(&memory);
    if (memory.free_size < 16384) {
        return false;
    }
    screen = lv_obj_create(NULL);
    if (screen == NULL) {
        return false;
    }
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x101b2b), 0);
    title = label(screen, 240, 60, 30);
    message = label(screen, 250, 55, 64);
    list = lv_obj_create(screen);
    spinner = lv_spinner_create(screen);
    if (spinner != NULL) {
        lv_anim_delete(spinner, NULL); /* started when shown: spinner_update() */
        spinner_wanted = false;
        spinner_running = false;
        lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(screen, spinner_screen_event, LV_EVENT_SCREEN_LOADED, NULL);
        lv_obj_add_event_cb(screen, spinner_screen_event, LV_EVENT_SCREEN_UNLOADED, NULL);
        lv_obj_add_event_cb(spinner, spinner_deleted, LV_EVENT_DELETE, NULL);
    }
    edge = lv_obj_create(lv_layer_top());
    bottom = lv_obj_create(lv_layer_top());
    exit_pill = lv_obj_create(lv_layer_top());
    top = lv_obj_create(lv_layer_top());
    quick = lv_obj_create(lv_layer_top());
    result_value = label(screen, 250, 55, 150);
    result_detail = label(screen, 270, 45, 205);
    back_button = lv_button_create(screen);
    surface = lv_obj_create(screen);
    if (surface == NULL || title == NULL || message == NULL || list == NULL || edge == NULL || bottom == NULL || top == NULL || quick == NULL || exit_pill == NULL || spinner == NULL ||
        result_value == NULL || result_detail == NULL || back_button == NULL) {
        return false;
    }
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(title, "Roundie / Aplikacje");
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_size(list, ROUNDIE_UI_WIDTH, ROUNDIE_UI_HEIGHT);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_bottom(list, LIST_END_SPACE, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    /* A straight scrollbar would be cut by the round panel. */
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_t *const strips[] = {edge, bottom, top, quick};
    for (unsigned i = 0; i < 4; i++) {
        lv_obj_remove_style_all(strips[i]);
        /* Press lock: the strip keeps the touch after the finger leaves it. */
        lv_obj_add_flag(strips[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
        /* The strip keeps the drag: no scrolling or gesture of what lies below. */
        lv_obj_remove_flag(strips[i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR |
                           LV_OBJ_FLAG_SCROLL_CHAIN_VER | LV_OBJ_FLAG_GESTURE_BUBBLE);
    }
    lv_obj_set_pos(edge, 0, EDGE_Y);
    lv_obj_set_size(edge, EDGE_WIDTH, EDGE_HEIGHT);
    lv_obj_set_pos(bottom, BOTTOM_X, BOTTOM_Y);
    lv_obj_set_size(bottom, BOTTOM_WIDTH, BOTTOM_HEIGHT);
    lv_obj_set_pos(top, BOTTOM_X, 0);
    lv_obj_set_size(top, BOTTOM_WIDTH, TOP_HEIGHT);
    /* Quick settings: an opaque full-screen panel, closed by a swipe up that
     * starts outside its buttons. */
    lv_obj_set_size(quick, ROUNDIE_UI_WIDTH, ROUNDIE_UI_HEIGHT);
    lv_obj_set_style_bg_color(quick, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(quick, LV_OPA_COVER, 0);
    quick_battery = label(quick, 240, 60, 44);
    lv_obj_t *hint = label(quick, 220, 70, 332);
    if (quick_battery == NULL || hint == NULL) {
        return false;
    }
    lv_obj_set_style_text_align(quick_battery, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x9aa5b1), 0);
    lv_label_set_text(hint, "Przesuń w górę, aby zamknąć");
    /* The last row holds the microphone and Wi-Fi switches side by side, each
     * hidden where the system has none. */
    static const char *const quick_labels[] = {"Jasność", "Wygaś ekran", "Uśpij", "Mikrofon", "Wi-Fi"};
    for (unsigned i = 0; i < 5; i++) {
        lv_obj_t *button = lv_button_create(quick);
        lv_obj_t *text = button != NULL ? lv_label_create(button) : NULL;
        if (text == NULL ||
            lv_obj_add_event_cb(button, quick_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i) == NULL) {
            return false;
        }
        if (i < 3) {
            lv_obj_set_size(button, QUICK_BUTTON_WIDTH, QUICK_BUTTON_HEIGHT);
            lv_obj_set_pos(button, ROUNDIE_UI_CENTER - QUICK_BUTTON_WIDTH / 2, 86 + (int32_t)i * 64);
        } else {
            lv_obj_set_size(button, QUICK_SWITCH_WIDTH, QUICK_BUTTON_HEIGHT);
            lv_obj_set_pos(button, i == 3 ? ROUNDIE_UI_CENTER - QUICK_SWITCH_GAP / 2 - QUICK_SWITCH_WIDTH
                                          : ROUNDIE_UI_CENTER + QUICK_SWITCH_GAP / 2,
                           86 + 3 * 64);
        }
        lv_label_set_text(text, quick_labels[i]);
        lv_obj_center(text);
        if (i == 0) {
            quick_brightness = text;
        } else if (i == 3) {
            quick_microphone = text;
            lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
        } else if (i == 4) {
            quick_network = text;
            lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
        }
    }
    lv_obj_remove_style_all(exit_pill);
    lv_obj_remove_flag(exit_pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(exit_pill, PILL_WIDTH, PILL_HEIGHT);
    lv_obj_set_style_radius(exit_pill, PILL_HEIGHT / 2, 0);
    lv_obj_set_style_bg_opa(exit_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(exit_pill, lv_color_hex(PILL_IDLE), 0);
    lv_obj_set_pos(spinner, 164, 180);
    lv_obj_set_size(spinner, 32, 32);
    lv_obj_set_style_text_align(result_value, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_align(result_detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(back_button, 100, 268);
    lv_obj_set_size(back_button, 160, 52);
    lv_obj_t *exit_text = lv_label_create(exit_pill);
    lv_obj_t *back_text = lv_label_create(back_button);
    if (exit_text == NULL || back_text == NULL ||
        lv_obj_add_event_cb(list, list_scrolled, LV_EVENT_SCROLL, NULL) == NULL ||
        lv_obj_add_event_cb(back_button, back_clicked, LV_EVENT_CLICKED, NULL) == NULL ||
        lv_obj_add_event_cb(surface, surface_touched, LV_EVENT_ALL, NULL) == NULL ||
        lv_obj_add_event_cb(edge, edge_swiped, LV_EVENT_ALL, (void *)(uintptr_t)SWIPE_LEFT_EDGE) == NULL ||
        lv_obj_add_event_cb(bottom, edge_swiped, LV_EVENT_ALL, (void *)(uintptr_t)SWIPE_BOTTOM_EDGE) == NULL ||
        lv_obj_add_event_cb(top, edge_swiped, LV_EVENT_ALL, (void *)(uintptr_t)SWIPE_TOP_EDGE) == NULL ||
        lv_obj_add_event_cb(quick, edge_swiped, LV_EVENT_ALL, (void *)(uintptr_t)SWIPE_QUICK_PANEL) == NULL) {
        return false;
    }
    lv_obj_set_style_text_color(exit_text, lv_color_hex(0xffffff), 0);
    lv_label_set_text(exit_text, LV_SYMBOL_CLOSE " Zamknij");
    lv_obj_center(exit_text);
    lv_label_set_text(back_text, "Wstecz");
    lv_obj_center(back_text);
    lv_obj_add_flag(back_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_style_all(surface);
    lv_obj_set_pos(surface, 0, 0);
    lv_obj_set_size(surface, ROUNDIE_UI_WIDTH, ROUNDIE_UI_HEIGHT);
    lv_obj_remove_flag(surface, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(surface, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(surface, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(surface, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(result_value, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(result_detail, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(edge, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(bottom, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(top, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(quick, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(exit_pill, LV_OBJ_FLAG_HIDDEN);
    for (unsigned i = 0; i < ROUNDIE_PACKAGES_MAX; i++) {
        rows[i] = lv_button_create(list);
        if (rows[i] == NULL) {
            return false;
        }
        lv_obj_set_pos(rows[i], SCREEN_RADIUS - ROW_WIDTH / 2, LIST_FIRST_ROW + (int32_t)i * ROW_STEP);
        lv_obj_set_size(rows[i], ROW_WIDTH, ROW_HEIGHT);
        lv_obj_set_style_pad_all(rows[i], 8, 0);
        names[i] = label(rows[i], 0, 0, 0);
        versions[i] = label(rows[i], 0, 0, 28);
        if (names[i] == NULL || versions[i] == NULL ||
            lv_obj_add_event_cb(rows[i], selected, LV_EVENT_CLICKED, (void *)(uintptr_t)i) == NULL) {
            return false;
        }
        /* The labels follow the row's width as it narrows. */
        lv_obj_set_width(names[i], lv_pct(100));
        lv_obj_set_width(versions[i], lv_pct(100));
        lv_obj_add_flag(rows[i], LV_OBJ_FLAG_HIDDEN);
    }
    /* Header and Refresh scroll with the rows, after them in child order. */
    list_title = label(list, 240, 60, 30);
    list_message = label(list, 250, 55, 64);
    retry = lv_button_create(list);
    lv_obj_t *text = retry != NULL ? lv_label_create(retry) : NULL;
    if (list_title == NULL || list_message == NULL || text == NULL ||
        lv_obj_add_event_cb(retry, refresh_clicked, LV_EVENT_CLICKED, NULL) == NULL) {
        return false;
    }
    lv_obj_set_style_text_align(list_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_align(list_message, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(list_title, "Roundie / Aplikacje");
    lv_obj_set_size(retry, 140, 44);
    lv_label_set_text(text, "Odśwież");
    lv_obj_center(text);
    create_time = (uint32_t)(roundie_time_us() - started);
    return true;
}

void roundie_launcher_gui_set_quick_settings(const roundie_launcher_quick_t *quick_settings)
{
    quick_actions = quick_settings;
}

void roundie_launcher_gui_bind(void)
{
    gui_task = roundie_thread_self();
    roundie_launcher_gui_report(true, false, 0, 0, 0, 0);
}

static uint32_t count_objects(lv_obj_t *object)
{
    if (object == NULL) {
        return 0;
    }
    uint32_t count = 1;
    for (uint32_t i = 0; i < lv_obj_get_child_count(object); i++) {
        count += count_objects(lv_obj_get_child(object, (int32_t)i));
    }
    return count;
}

int64_t roundie_launcher_gui_deadline(void)
{
    if (gui_task == ROUNDIE_THREAD_NONE || roundie_thread_self() != gui_task || disabled) {
        return INT64_MAX;
    }
    if (quick_actions == NULL || quick == NULL || lv_obj_has_flag(quick, LV_OBJ_FLAG_HIDDEN)) {
        return INT64_MAX;
    }
    return quick_battery_read_us + QUICK_BATTERY_PERIOD_US;
}

void roundie_launcher_gui_pump(bool safe)
{
    if (!safe) {
        alarm_pump();
    }
    recording_pump(); /* in Safe Mode too: the path may still be open */
    if (gui_task == ROUNDIE_THREAD_NONE || roundie_thread_self() != gui_task) {
        return;
    }
    if (safe) {
        if (!disabled) {
            /* Once, before the recovery screen cleans the active one: a
             * frame copy in flight releases its hold (F28), and the alarm
             * panel no longer covers that screen (F29). */
            view_delete();
            alarm_hide();
        }
        disabled = true;
        if (edge != NULL) {
            lv_obj_add_flag(edge, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(bottom, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(top, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(quick, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(exit_pill, LV_OBJ_FLAG_HIDDEN);
        }
        /* Safe Mode may clean the active root; never dereference it afterward. */
        roundie_watchface_gui_abandon();
        roundie_launcher_gui_report(false, false, 0, 0, 0, 0);
        return;
    }
    if (disabled) {
        return;
    }
    roundie_launcher_status(&model);
    if (model.state == ROUNDIE_NAV_WAITING) {
        return;
    }
    if (creation_failed && model.revision == failed_revision) {
        return; /* Retry only after explicit, successful refresh. */
    }
    if (screen == NULL && !create()) {
        if (edge != NULL) {
            lv_obj_delete(edge);
            edge = NULL;
        }
        lv_obj_t **const chrome[] = {&bottom, &top, &quick};
        for (unsigned i = 0; i < 3; i++) {
            if (*chrome[i] != NULL) {
                lv_obj_delete(*chrome[i]);
                *chrome[i] = NULL;
            }
        }
        if (exit_pill != NULL) {
            lv_obj_delete(exit_pill);
            exit_pill = NULL;
        }
        if (screen != NULL) {
            lv_obj_delete(screen);
            screen = NULL;
        }
        spinner_wanted = false;
        spinner_running = false;
        creation_failed = true;
        failed_revision = model.revision;
        roundie_launcher_gui_failed();
        return; /* Boot confirmation/recovery never depends on launcher. */
    }
    creation_failed = false;
    if (quick_actions != NULL && !lv_obj_has_flag(quick, LV_OBJ_FLAG_HIDDEN)) {
        quick_update_battery(false);
    }
    bool idle = model.state == ROUNDIE_NAV_LIST || model.state == ROUNDIE_NAV_ERROR;
    bool running = model.state == ROUNDIE_NAV_ACTIVE || model.state == ROUNDIE_NAV_LOADING ||
        model.state == ROUNDIE_NAV_EXITING;
    uint32_t latency = 0;
    if (painted_state != model.state || painted_revision != model.revision ||
        painted_change != model.changed_us || painted_generation != model.generation) {
        int64_t apply_started = roundie_time_us();
        latency = model.changed_us > 0 ? elapsed_us(apply_started, model.changed_us) : 0;
        reset_input();
        painted_state = model.state;
        painted_revision = model.revision;
        painted_change = model.changed_us;
        painted_generation = model.generation;
        bool result = model.state == ROUNDIE_NAV_RESULT;
        lv_label_set_text(title, result ? model.selected_name : "Roundie / Aplikacje");
        if (result) {
            if (model.executed) {
                lv_label_set_text_fmt(result_value, "%" PRId32, model.app_result);
            } else {
                lv_label_set_text(result_value, "Brak wyniku aplikacji");
            }
            if (model.result_success) {
                lv_label_set_text(result_detail, "Wykonanie zakończone");
            } else {
                lv_label_set_text_fmt(result_detail, "Ładowanie: %" PRId32 "  Działanie: %" PRId32 "\n%s",
                    model.loader_result, model.launch_result != 0 ? model.launch_result : model.unload_result, model.error);
            }
            lv_obj_remove_flag(result_value, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(result_detail, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(back_button, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(result_value, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(result_detail, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(back_button, LV_OBJ_FLAG_HIDDEN);
        }
        for (unsigned i = 0; i < ROUNDIE_PACKAGES_MAX; i++) {
            if (i >= model.count) {
                lv_obj_add_flag(rows[i], LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            const roundie_launcher_entry_t *entry = &model.entries[i];
            lv_label_set_text(names[i], entry->name[0] != '\0' ? entry->name : entry->id);
            lv_label_set_text_fmt(versions[i], "%u.%u.%u  /  %s", entry->version[0],
                entry->version[1], entry->version[2], entry->health == ROUNDIE_PACKAGE_OK ?
                entry->id : entry->health == ROUNDIE_PACKAGE_INCOMPATIBLE ? "Niezgodna" : "Niedostępna");
            lv_obj_remove_flag(rows[i], LV_OBJ_FLAG_HIDDEN);
            if (model.state == ROUNDIE_NAV_LIST && entry->health == ROUNDIE_PACKAGE_OK) {
                lv_obj_remove_state(rows[i], LV_STATE_DISABLED);
            } else {
                lv_obj_add_state(rows[i], LV_STATE_DISABLED);
            }
        }
        const char *text = result ? (model.result_success ? "Aplikacja zakończona" :
                model.executed ? "Błąd wykonania lub zwolnienia zasobów" : "Nie udało się uruchomić aplikacji") :
            model.state == ROUNDIE_NAV_REFRESHING ? "Wczytywanie aplikacji..." :
            model.state == ROUNDIE_NAV_REQUESTED || model.state == ROUNDIE_NAV_LOADING ? "Ładowanie..." :
            model.state == ROUNDIE_NAV_EXITING ? "Zamykanie aplikacji..." :
            model.state == ROUNDIE_NAV_ACTIVE ? "Aplikacja działa" :
            model.state == ROUNDIE_NAV_ERROR ? "Lista niedostępna. Dotknij Odśwież." :
            model.launch_result != 0 ? "Nie uruchomiono. Wybierz ponownie." :
            model.unload_result != 0 ? "Błąd aplikacji. Wybierz ponownie." :
            model.count == 0 ? "Brak zainstalowanych aplikacji" : "Wybierz aplikację";
        lv_label_set_text(message, text);
        lv_label_set_text(list_message, text);
        if (idle) {
            /* The list carries its own header, which scrolls with it. */
            lv_obj_add_flag(title, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(message, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(retry, SCREEN_RADIUS - 70, LIST_FIRST_ROW + (int32_t)model.count * ROW_STEP + 6);
            lv_obj_remove_flag(list, LV_OBJ_FLAG_HIDDEN);
            spinner_show(false);
            if (painted_list_revision != model.revision) {
                painted_list_revision = model.revision;
                lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
            }
            lv_obj_update_layout(list);
            list_transform();
        } else {
            lv_obj_remove_flag(title, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(message, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(list, LV_OBJ_FLAG_HIDDEN);
            if (result) {
                spinner_show(false);
            } else {
                spinner_show(true);
            }
        }
        swipe_armed = false;
        lv_obj_t *pill_text = lv_obj_get_child(exit_pill, 0);
        lv_obj_set_style_bg_color(exit_pill, lv_color_hex(PILL_IDLE), 0);
        lv_obj_add_flag(edge, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(bottom, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(top, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(exit_pill, LV_OBJ_FLAG_HIDDEN);
        bool home_running = running && model.generation != 0 && model.state != ROUNDIE_NAV_EXITING &&
            model.home_active;
        bool face = model.state == ROUNDIE_NAV_HOME;
        if (!home_running && !face) {
            lv_obj_add_flag(quick, LV_OBJ_FLAG_HIDDEN);
        }
        if ((home_running || face) && quick_actions != NULL) {
            lv_obj_remove_flag(top, LV_OBJ_FLAG_HIDDEN);
        }
        if (face) {
            /* The WatchFaceHost screen is Home: the strips lie on the top
             * layer above it, so no face can capture these gestures. */
            lv_obj_remove_flag(bottom, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(pill_text, LV_SYMBOL_LIST " Aplikacje");
        } else if (running && model.generation != 0 && model.state != ROUNDIE_NAV_EXITING) {
            /* Home has no Close: a swipe up from the bottom opens the list. */
            lv_obj_remove_flag(model.home_active ? bottom : edge, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(pill_text, model.home_active ? LV_SYMBOL_LIST " Aplikacje" : LV_SYMBOL_CLOSE " Zamknij");
        } else if (running && model.generation != 0) {
            /* Accepted: the pill stays at the top centre until unloaded. */
            lv_obj_set_pos(exit_pill, ROUNDIE_UI_CENTER - PILL_WIDTH / 2, 12);
            lv_label_set_text(pill_text, model.home_active ? "Aplikacje..." : "Zamykanie...");
            lv_obj_remove_flag(exit_pill, LV_OBJ_FLAG_HIDDEN);
        } else if ((model.state == ROUNDIE_NAV_LIST && model.home_available) || (model.home_face && idle)) {
            lv_obj_remove_flag(edge, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(pill_text, LV_SYMBOL_HOME " Zegarek");
        }
        bool viewing = model.state == ROUNDIE_NAV_ACTIVE && model.generation != 0 && !model.home_active;
        if (!viewing && !lv_obj_has_flag(surface, LV_OBJ_FLAG_HIDDEN)) {
            roundie_elf_input4_cancel();
            lv_obj_add_flag(surface, LV_OBJ_FLAG_HIDDEN);
            view_delete();
        } else if (viewing) {
            lv_obj_remove_flag(surface, LV_OBJ_FLAG_HIDDEN);
        }
        if ((!running || idle) && !face) {
            lv_screen_load(screen);
        }
        if (result) {
            int64_t applied_at = roundie_time_us();
            char expected[24];
            snprintf(expected, sizeof(expected), "%" PRId32, model.app_result);
            roundie_launcher_result_report(model.result_request,
                lv_screen_active() == screen && strcmp(lv_label_get_text(title), model.selected_name) == 0 &&
                    strcmp(lv_label_get_text(result_value), model.executed ? expected : "Brak wyniku aplikacji") == 0 &&
                    !lv_obj_has_flag(back_button, LV_OBJ_FLAG_HIDDEN),
                elapsed_us(applied_at, apply_started), model.completed_us > 0 ?
                    elapsed_us(applied_at, model.completed_us) : 0);
        }
        int64_t applied_at = roundie_time_us();
        roundie_launcher_painted(model.state, model.request, model.generation, applied_at,
            elapsed_us(applied_at, model.changed_us));
    }
    if (surface != NULL && !lv_obj_has_flag(surface, LV_OBJ_FLAG_HIDDEN)) {
        view_present();
    }
    /* After the paint: on entering Home it loads the face screen; on leaving
     * it the launcher screen is already loaded and the face is hidden. */
    if (model.home_face) {
        roundie_watchface_gui_pump(model.state == ROUNDIE_NAV_HOME);
    }
    lv_mem_monitor_t memory;
    lv_mem_monitor(&memory);
    roundie_launcher_gui_report(true, lv_screen_active() == screen,
        count_objects(screen) + count_objects(edge) + count_objects(bottom) + count_objects(top) +
            count_objects(quick) + count_objects(exit_pill), (uint32_t)memory.free_size,
        create_time, latency);
}
