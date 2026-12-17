/* ABI 4 display service v1 (docs/device-services.md section 12.3).
 *
 * The board code configures the logical geometry once; the GUI task, which
 * owns the screen, reports each applied state with roundie_elf_display4_set().
 * Applications read copies and subscribe; no call reaches the panel. */
#include <string.h>
#include "display4_state.h"
#include "manager_private.h"
#include "rep4_struct.h"

static roundie_lock_t display_lock = ROUNDIE_LOCK_INITIALIZER;
static rep_display_info_t display_info;
static rep4_display_t display_state;

void roundie_elf_display4_configure(const roundie_elf_display_config_t *config)
{
    rep_display_info_t info;
    rep4_display_info(config->width, config->height, config->round, config->emissive, &info);
    uint32_t features = REP_DISPLAY_F_STATE;
    if (config->brightness) {
        features |= REP_DISPLAY_F_BRIGHTNESS;
    }
    if (roundie_elf_service_add(REP_SVC_DISPLAY, 0, features, &roundie_elf_display4_table, NULL)) {
        display_info = info;
    }
}

void roundie_elf_display4_set(bool on, uint8_t brightness, bool kept_on, bool leased_brightness)
{
    uint8_t flags = 0;
    if (kept_on) {
        flags |= REP_DISPLAY_KEPT_ON;
    }
    if (leased_brightness) {
        flags |= REP_DISPLAY_LEASED_BRIGHTNESS;
    }
    /* Posted under display_lock, so a subscription's first event (posted
     * under it too) never overwrites a newer state. Lock order: display_lock,
     * then the runtime lock. The wake follows the unlock. */
    bool wake = false;
    roundie_lock(&display_lock);
    int64_t now = roundie_time_us();
    if (rep4_display_set(&display_state, on ? REP_DISPLAY_ON : REP_DISPLAY_OFF, brightness, flags, now)) {
        rep_event_v4_t event;
        rep4_display_event(&display_state.state, (uint64_t)now, &event);
        wake = roundie_elf_sub_post_deferred(REP_SVC_DISPLAY, REP_DISPLAY_TOPIC_STATE, &event);
    }
    roundie_unlock(&display_lock);
    if (wake) {
        roundie_elf_wake();
    }
}

static int32_t display_describe(uint32_t instance, rep_display_info_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    int32_t written = rep4_struct_write(out, sizeof(display_info), &display_info, sizeof(display_info));
    return written < 0 ? written : REP_OK;
}

static int32_t display_state_read(uint32_t instance, rep_display_state_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    rep_display_state_t state;
    memset(&state, 0, sizeof(state));
    state.struct_size = sizeof(state);
    roundie_lock(&display_lock);
    bool known = display_state.known;
    if (known) {
        state = display_state.state;
    }
    roundie_unlock(&display_lock);
    int32_t written = rep4_struct_write(out, sizeof(state), &state, sizeof(state));
    if (written < 0) {
        return written;
    }
    return known ? REP_OK : REP_ERR_UNAVAILABLE;
}

static int32_t display_subscribe(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    if (topic != REP_DISPLAY_TOPIC_STATE || flags != 0) {
        return REP_ERR_INVALID;
    }
    rep_handle_t handle = 0;
    bool wake = false;
    roundie_lock(&display_lock);
    int32_t result = roundie_elf_sub_open(instance, REP_SVC_DISPLAY, (uint16_t)topic, &handle);
    if (result == REP_OK && display_state.known) {
        rep_event_v4_t event;
        rep4_display_event(&display_state.state, (uint64_t)roundie_time_us(), &event);
        wake = roundie_elf_sub_post_handle_deferred(handle, &event);
    }
    roundie_unlock(&display_lock);
    if (wake) {
        roundie_elf_wake();
    }
    *out = handle;
    return result;
}

const rep_display_service_v1_t roundie_elf_display4_table = {
    {REP_SVC_DISPLAY, 1, 0, sizeof(rep_display_service_v1_t), 0},
    display_describe,
    display_state_read,
    display_subscribe,
};
