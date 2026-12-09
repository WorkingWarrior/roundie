/* ABI 4 power service v1 (docs/device-services.md section 12.10).
 *
 * The board's sensor task samples the battery and passes a neutral sample to
 * roundie_elf_power4_update(); this file derives the reported state (flags,
 * hysteresis, dead bands), keeps the latest one and posts it to the
 * subscriptions. Applications only read the copy: no call reaches the
 * hardware, and nothing here knows the board. */
#include <string.h>
#include "manager_private.h"
#include "power4_state.h"
#include "rep4_struct.h"
#include "rep/rep4_power.h"

static roundie_lock_t power_lock = ROUNDIE_LOCK_INITIALIZER;
static rep4_power_state_t power_state;

void roundie_elf_power4_update(const roundie_elf_power_sample_t *sample)
{
    /* Posted under power_lock, so a subscription's first event (posted under
     * it too) can never overwrite a newer state. Lock order: power_lock, then
     * the runtime lock. */
    roundie_lock(&power_lock);
    bool changed = rep4_power_update(&power_state, sample);
    if (changed && power_state.available) {
        rep_event_v4_t event;
        rep4_power_event(&power_state.reported, (uint64_t)roundie_time_us(), &event);
        roundie_elf_sub_post(REP_SVC_POWER, REP_POWER_TOPIC_BATTERY, &event);
    }
    roundie_unlock(&power_lock);
}

static int32_t power_battery(uint32_t instance, rep_power_battery_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    rep_power_battery_t latest;
    memset(&latest, 0, sizeof(latest));
    latest.struct_size = sizeof(latest);
    roundie_lock(&power_lock);
    bool available = power_state.available;
    if (available) {
        latest = power_state.latest;
    }
    roundie_unlock(&power_lock);
    int32_t written = rep4_struct_write(out, sizeof(latest), &latest, sizeof(latest));
    if (written < 0) {
        return written;
    }
    return available ? REP_OK : REP_ERR_UNAVAILABLE;
}

static int32_t power_subscribe(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    if (topic != REP_POWER_TOPIC_BATTERY || flags != 0) {
        return REP_ERR_INVALID;
    }
    rep_handle_t handle = 0;
    roundie_lock(&power_lock);
    int32_t result = roundie_elf_sub_open(instance, REP_SVC_POWER, (uint16_t)topic, &handle);
    if (result == REP_OK && power_state.available) {
        /* The current state follows at once (header: first event). */
        rep_event_v4_t event;
        rep4_power_event(&power_state.reported, (uint64_t)roundie_time_us(), &event);
        roundie_elf_sub_post_handle(handle, &event);
    }
    roundie_unlock(&power_lock);
    *out = handle;
    return result;
}

const rep_power_service_v1_t roundie_elf_power4_table = {
    {REP_SVC_POWER, 1, 0, sizeof(rep_power_service_v1_t), 0},
    power_battery,
    power_subscribe,
};
