/* ABI 4 ui service v1 (docs/device-services.md section 12.2).
 *
 * A thin layer over the ABI 3 widget bridge (roundie_app_ui): the bridge
 * validates requests, owns the bounded command queue and the widgets' shadow
 * values, and the GUI task realises them. This file maps ABI 4 handles and
 * status codes onto it and turns bridge input into state events of the view
 * handle. The bridge's owner generation is the ABI 4 instance.
 *
 * Lock order: ui_lock, then the bridge's lock or the runtime lock. The bridge
 * calls the sink without its own lock. */
#include <string.h>
#include "esp_log.h"
#include "manager_private.h"
#include "rep4_struct.h"
#include "roundie_app_ui.h"
#include "roundie_elf_ui.h"
#include "ui4_state.h"

#define VIEW_TOPIC 1U
_Static_assert(REP_UI_TYPE_CANVAS == ROUNDIE_UI_CANVAS, "ABI 4 CANVAS is the bridge's CANVAS");
#define TRANSITION_TRIES 5U

static const char *TAG = "ui4";
static roundie_lock_t ui_lock = ROUNDIE_LOCK_INITIALIZER;
static rep4_ui_t ui;
static uint16_t view_width;
static uint16_t view_height;

static bool view_subscribed(void)
{
    return roundie_elf_sub_count(REP_SVC_UI, VIEW_TOPIC) != 0;
}

/* Bridge input (GUI task, or a diagnostic injection), no bridge lock held. */
static bool ui_sink(uint32_t generation, uint32_t type, uint32_t widget, uint32_t payload, bool coalesce,
                    int64_t posted_us)
{
    (void)coalesce;
    rep_event_v4_t event;
    roundie_lock(&ui_lock);
    bool built = ui.open && !ui.closing && ui.instance == generation &&
        rep4_ui_input(&ui, widget, type == REP3_EVENT_BUTTON, (int32_t)payload, (uint64_t)posted_us, &event);
    bool wake = built && roundie_elf_sub_post_handle_deferred(ui.handle, &event);
    roundie_unlock(&ui_lock);
    if (wake) {
        roundie_elf_wake();
    }
    return wake;
}

/* Under ui_lock: the view handle was closed by the application. Requests the
 * view's removal without waiting (the GUI does it); retired at the next
 * view_open or at stop. */
static void sync_locked(void)
{
    if (ui.open && !ui.closing && !view_subscribed()) {
        ui.closing = true;
        roundie_ui_destroy(ui.instance, ui.view);
    }
}

/* Under ui_lock: gives the bridge back once the view is gone. */
static void retire_locked(void)
{
    if (ui.open && ui.closing && roundie_ui_retire(ui.instance)) {
        rep4_ui_reset(&ui);
    }
}

/* Executor, outside every lock (it waits for the GUI, at most about 1 s per
 * try). A transition still in flight is not overtaken: try again. */
static bool transition(uint32_t instance, roundie_ui_transition_t operation)
{
    for (uint32_t i = 0; i < TRANSITION_TRIES; i++) {
        if (roundie_ui_transition(instance, operation)) {
            return true;
        }
        roundie_sleep_ms(20);
    }
    return false;
}

static void ui4_suspended(void)
{
    roundie_lock(&ui_lock);
    bool owned = ui.open && !ui.closing;
    uint32_t instance = ui.instance;
    roundie_unlock(&ui_lock);
    if (owned && !transition(instance, ROUNDIE_UI_HIDE)) {
        ESP_LOGW(TAG, "view hide failed");
    }
}

static void ui4_resumed(void)
{
    roundie_lock(&ui_lock);
    sync_locked();
    bool owned = ui.open && !ui.closing;
    uint32_t instance = ui.instance;
    roundie_unlock(&ui_lock);
    if (owned && !transition(instance, ROUNDIE_UI_SHOW)) {
        ESP_LOGW(TAG, "view show failed");
    }
}

/* Executor, after the core closed the instance's handles: no input reaches
 * the instance any more. The view goes, and the bridge is given back. */
static void ui4_stopped(void)
{
    roundie_lock(&ui_lock);
    bool owned = ui.open;
    uint32_t instance = ui.instance;
    ui.closing = true;
    roundie_unlock(&ui_lock);
    if (!owned) {
        return;
    }
    roundie_ui_close_admission(instance);
    bool destroyed = transition(instance, ROUNDIE_UI_DESTROY);
    roundie_lock(&ui_lock);
    retire_locked();
    bool retired = !ui.open;
    roundie_unlock(&ui_lock);
    if (!destroyed || !retired) {
        ESP_LOGW(TAG, "view teardown pending (destroy %d)", destroyed);
    }
}

/* After the last application code: a teardown the GUI did not finish at
 * stop gets a second try; a bridge still owned refuses the next view. */
static void ui4_ended(void)
{
    roundie_lock(&ui_lock);
    bool owned = ui.open;
    uint32_t instance = ui.instance;
    roundie_unlock(&ui_lock);
    if (!owned) {
        return;
    }
    bool destroyed = transition(instance, ROUNDIE_UI_DESTROY);
    roundie_lock(&ui_lock);
    retire_locked();
    bool retired = !ui.open;
    roundie_unlock(&ui_lock);
    if (!retired) {
        ESP_LOGE(TAG, "view not retired (destroy %d)", destroyed);
    }
}

static const roundie_elf_service_ops_t ui4_ops = {ui4_stopped, ui4_suspended, ui4_resumed, NULL, ui4_ended};

void roundie_elf_ui4_configure(uint16_t width, uint16_t height)
{
    if (width != ROUNDIE_UI_WIDTH || height != ROUNDIE_UI_HEIGHT) {
        return; /* the bridge validates the 360 x 360 contract space */
    }
    if (roundie_elf_service_add(REP_SVC_UI, 0, REP_UI_F_WIDGETS | REP_UI_F_ROUND | REP_UI_F_CANVAS, &roundie_elf_ui4_table,
                                &ui4_ops)) {
        view_width = width;
        view_height = height;
    }
}

/* The bridge's cause of the refusal just counted. */
static int32_t refusal_status(void)
{
    roundie_ui_status_t status;
    roundie_ui_status(&status);
    switch (status.reject_reason) {
    case ROUNDIE_UI_REJECT_FULL:
    case ROUNDIE_UI_REJECT_TRANSITION:
        return REP_ERR_BUSY;
    case ROUNDIE_UI_REJECT_ERROR:
        return REP_ERR_IO;
    case ROUNDIE_UI_REJECT_CLOSED:
        return REP_ERR_STALE;
    default:
        return REP_ERR_INVALID;
    }
}

static int32_t ui_describe(uint32_t instance, rep_ui_info_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    rep_ui_info_t info = {
        .struct_size = sizeof(info),
        .width = view_width,
        .height = view_height,
        .widgets = REP_UI_VIEW_WIDGETS,
        .text_max = REP_UI_TEXT_MAX,
        .list_items = REP_UI_LIST_ITEM_LIMIT,
        .safe_radius = ROUNDIE_UI_SAFE_RADIUS,
        .slider_limit = REP_UI_SLIDER_RANGE_LIMIT,
        .clock_period = REP_UI_CLOCK_HANDS_PERIOD,
    };
    int32_t written = rep4_struct_write(out, sizeof(info), &info, sizeof(info));
    return written < 0 ? written : REP_OK;
}

static int32_t ui_view_open(uint32_t instance, uint32_t flags, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    if (flags != 0) {
        return REP_ERR_INVALID;
    }
    if (roundie_elf_draw4_covers_view()) {
        return REP_ERR_BUSY; /* a draw canvas holds the whole view */
    }
    roundie_lock(&ui_lock);
    sync_locked();
    retire_locked();
    if (ui.open) {
        roundie_unlock(&ui_lock);
        return REP_ERR_BUSY; /* the view, or the previous one still going */
    }
    if (!roundie_ui_open(instance, ui_sink)) {
        roundie_unlock(&ui_lock);
        return REP_ERR_UNAVAILABLE; /* the GUI is not bound or another owner holds it */
    }
    rep_ui_widget_v2_t request;
    rep4_ui_view_request(&request, view_width, view_height);
    uint32_t view = roundie_ui_create(instance, &request);
    if (view == 0) {
        result = refusal_status();
        roundie_ui_release_unused(instance);
        roundie_unlock(&ui_lock);
        return result == REP_ERR_INVALID ? REP_ERR_UNAVAILABLE : result;
    }
    rep_handle_t handle = 0;
    result = roundie_elf_sub_open(instance, REP_SVC_UI, VIEW_TOPIC, &handle);
    rep4_ui_open(&ui, instance, handle, view);
    if (result != REP_OK) {
        /* No handle: the view is removed like a closed one. */
        ui.closing = true;
        roundie_ui_destroy(instance, view);
    } else if (!roundie_ui_show_queued(instance)) {
        ESP_LOGW(TAG, "view show not queued");
    }
    roundie_unlock(&ui_lock);
    *out = handle;
    return result;
}

/* Under ui_lock: `view` is the caller's open view. */
static int32_t view_check_locked(uint32_t instance, rep_handle_t view)
{
    sync_locked();
    if (!ui.open || ui.closing || ui.instance != instance || view == 0 || ui.handle != view) {
        return REP_ERR_STALE;
    }
    return REP_OK;
}

/* Under ui_lock: `widget` is one of the caller's view's widgets; 0 is the
 * view itself when `view_allowed`. */
static int32_t widget_check_locked(uint32_t instance, uint32_t widget, bool view_allowed)
{
    sync_locked();
    if (!ui.open || ui.closing || ui.instance != instance) {
        return REP_ERR_STALE;
    }
    if (widget == 0 && view_allowed) {
        return REP_OK;
    }
    return rep4_ui_find(&ui, widget) != NULL ? REP_OK : REP_ERR_STALE;
}

int32_t roundie_elf_ui4_canvas(uint32_t instance, uint32_t widget, uint16_t *width, uint16_t *height)
{
    roundie_lock(&ui_lock);
    int32_t result = widget_check_locked(instance, widget, false);
    const rep4_ui_widget_t *entry = result == REP_OK ? rep4_ui_find(&ui, widget) : NULL;
    if (entry != NULL && entry->type != REP_UI_TYPE_CANVAS) {
        result = REP_ERR_INVALID;
    }
    if (result == REP_OK) {
        *width = entry->width;
        *height = entry->height;
    }
    roundie_unlock(&ui_lock);
    return result;
}

static int32_t ui_create(uint32_t instance, rep_handle_t view, const rep_ui_spec_t *spec, uint32_t *out_widget)
{
    if (!roundie_elf_app_range(instance, out_widget, sizeof(*out_widget), true) ||
        ((uintptr_t)out_widget & 3U) != 0 || !roundie_elf_app_range(instance, spec, sizeof(uint32_t), false)) {
        return REP_ERR_INVALID;
    }
    *out_widget = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    uint32_t size = rep4_struct_size(spec);
    if (size < sizeof(rep_ui_spec_t) || !roundie_elf_app_range(instance, spec, size, false)) {
        return REP_ERR_INVALID;
    }
    rep_ui_spec_t copy;
    result = rep4_struct_read(spec, sizeof(copy), &copy, sizeof(copy));
    if (result != REP_OK) {
        return result;
    }
    rep_ui_widget_v2_t request;
    roundie_lock(&ui_lock);
    result = view_check_locked(instance, view);
    if (result == REP_OK) {
        result = rep4_ui_spec_request(&copy, ui.view, &request);
    }
    if (result == REP_OK) {
        uint32_t used = 0;
        for (uint32_t i = 0; i < REP4_UI_WIDGETS; i++) {
            used += ui.widgets[i].widget != 0;
        }
        result = used >= REP_UI_VIEW_WIDGETS ? REP_ERR_LIMIT : REP_OK;
    }
    uint32_t widget = 0;
    if (result == REP_OK) {
        widget = copy.type == REP_UI_TYPE_CANVAS ? roundie_ui_create_canvas(instance, &request) :
            roundie_ui_create(instance, &request);
        result = widget != 0 ? REP_OK : refusal_status();
    }
    if (result == REP_OK && !rep4_ui_add(&ui, widget, copy.type)) {
        result = REP_ERR_LIMIT; /* not reached: the bridge holds as many */
    }
    if (result == REP_OK && copy.type == REP_UI_TYPE_CANVAS) {
        rep4_ui_widget_t *entry = rep4_ui_find(&ui, widget);
        entry->width = (uint16_t)copy.width; /* the bridge accepted 1..360 */
        entry->height = (uint16_t)copy.height;
    }
    roundie_unlock(&ui_lock);
    *out_widget = result == REP_OK ? widget : 0;
    return result;
}

static int32_t update(uint32_t instance, uint32_t widget, const rep_ui_update_t *request, bool view_allowed)
{
    roundie_lock(&ui_lock);
    int32_t result = widget_check_locked(instance, widget, view_allowed);
    if (result == REP_OK) {
        rep_ui_update_t copy = *request;
        copy.widget = widget == 0 ? ui.view : widget;
        result = roundie_ui_update(instance, &copy) == 0 ? REP_OK : refusal_status();
    }
    roundie_unlock(&ui_lock);
    return result;
}

static int32_t ui_set(uint32_t instance, uint32_t widget, uint32_t property, int32_t value)
{
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    rep_ui_update_t request;
    result = rep4_ui_set_request(widget, property, value, &request);
    if (result != REP_OK) {
        return result;
    }
    /* Widget 0, the view, takes only its background colour. */
    if (widget == 0 && property != REP_UI_PROP_COLOR) {
        return REP_ERR_INVALID;
    }
    return update(instance, widget, &request, true);
}

static int32_t ui_set_text(uint32_t instance, uint32_t widget, const char *text, uint32_t length)
{
    if (length > REP_UI_TEXT_MAX || (length != 0 && !roundie_elf_app_range(instance, text, length, false))) {
        return REP_ERR_INVALID;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    rep_ui_update_t request;
    result = rep4_ui_text_request(widget, text, length, &request);
    if (result != REP_OK) {
        return result;
    }
    return update(instance, widget, &request, false);
}

static int32_t ui_widget_state(uint32_t instance, uint32_t widget, rep_ui_widget_state_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    rep_ui_widget_state_t state = {.struct_size = sizeof(state)};
    roundie_lock(&ui_lock);
    result = widget_check_locked(instance, widget, false);
    if (result == REP_OK) {
        state.activations = rep4_ui_find(&ui, widget)->activations;
        /* Only value widgets have a shadow; the others report zeros. */
        roundie_ui_shadow(instance, widget, &state.committed, &state.requested, &state.pending);
    }
    roundie_unlock(&ui_lock);
    int32_t written = rep4_struct_write(out, sizeof(state), &state, sizeof(state));
    if (written < 0) {
        return written;
    }
    return result;
}

const rep_ui_service_v1_t roundie_elf_ui4_table = {
    {REP_SVC_UI, 1, 0, sizeof(rep_ui_service_v1_t), 0},
    ui_describe,
    ui_view_open,
    ui_create,
    ui_set,
    ui_set_text,
    ui_widget_state,
};
