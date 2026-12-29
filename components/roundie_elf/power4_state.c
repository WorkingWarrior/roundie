/* Pure state of the ABI 4 power service: flags, hysteresis, dead bands
 * (docs/device-services.md section 12.10, rep/rep4_power.h). */
#include <string.h>
#include "power4_state.h"

static bool exceeds(int32_t now, int32_t before, uint32_t band)
{
    int32_t difference = now - before;
    if (difference < 0) {
        difference = -difference;
    }
    return (uint32_t)difference >= band;
}

/* LOW and CRITICAL: set at or below the threshold, cleared only at or above
 * the threshold plus the hysteresis; without a valid percent both clear. */
static uint32_t level_flags(uint32_t previous, bool percent_valid, uint16_t percent)
{
    uint32_t flags = 0;
    if (!percent_valid) {
        return 0;
    }
    if (percent <= REP_POWER_LOW_PERCENT ||
        ((previous & REP_POWER_LOW) != 0 && percent < REP_POWER_LOW_PERCENT + REP_POWER_HYSTERESIS_PERCENT)) {
        flags |= REP_POWER_LOW;
    }
    if (percent <= REP_POWER_CRITICAL_PERCENT ||
        ((previous & REP_POWER_CRITICAL) != 0 &&
         percent < REP_POWER_CRITICAL_PERCENT + REP_POWER_HYSTERESIS_PERCENT)) {
        flags |= REP_POWER_CRITICAL;
    }
    return flags;
}

bool rep4_power_update(rep4_power_state_t *state, const roundie_elf_power_sample_t *sample)
{
    rep_power_battery_t next;
    memset(&next, 0, sizeof(next));
    next.struct_size = sizeof(next);
    next.sampled_us = (uint64_t)sample->sampled_us;
    if (!sample->answered) {
        bool changed = state->available;
        state->available = false;
        if (changed) {
            state->revision++;
        }
        return changed;
    }
    uint32_t flags = 0;
    if (sample->present) {
        flags |= REP_POWER_PRESENT;
    }
    if (sample->present && sample->percent_valid && sample->percent <= 100) {
        flags |= REP_POWER_PERCENT_VALID;
        next.percent = sample->percent;
        if (sample->estimated) {
            flags |= REP_POWER_ESTIMATED;
        }
    }
    if (sample->present && sample->voltage_valid) {
        flags |= REP_POWER_VOLTAGE_VALID;
        next.voltage_mv = sample->voltage_mv;
    }
    if (sample->present && sample->current_valid) {
        flags |= REP_POWER_CURRENT_VALID;
        next.current_ma = sample->current_ma;
    }
    if (sample->present && sample->temperature_valid) {
        flags |= REP_POWER_TEMPERATURE_VALID;
        next.temperature_deci_c = sample->temperature_deci_c;
    }
    if (sample->present && sample->charging) {
        flags |= REP_POWER_CHARGING;
    }
    /* Without a sense line, external power is known only while charging. */
    if (sample->external_power_valid ? sample->external_power : (sample->present && sample->charging)) {
        flags |= REP_POWER_EXTERNAL_POWER;
    }
    if (sample->present && sample->charge_done_valid && sample->charge_done) {
        flags |= REP_POWER_FULL;
    }
    uint32_t previous = state->available ? state->reported.flags : 0;
    flags |= level_flags(previous, (flags & REP_POWER_PERCENT_VALID) != 0, next.percent);
    next.flags = flags;

    const rep_power_battery_t *last = &state->reported;
    bool changed = !state->available || flags != last->flags || next.percent != last->percent ||
        exceeds(next.voltage_mv, last->voltage_mv, REP_POWER_DEADBAND_MV) ||
        exceeds(next.current_ma, last->current_ma, REP_POWER_DEADBAND_MA) ||
        exceeds(next.temperature_deci_c, last->temperature_deci_c, REP_POWER_DEADBAND_DECI_C);
    state->available = true;
    if (changed) {
        state->revision++;
        next.revision = state->revision;
        state->reported = next;
    }
    /* The latest sample is returned by battery() even inside a dead band;
     * its revision stays that of the last reported change. */
    next.revision = state->revision;
    state->latest = next;
    return changed;
}

void rep4_power_event(const rep_power_battery_t *battery, uint64_t posted_us, rep_event_v4_t *event)
{
    rep_power_battery_event_t payload;
    memset(&payload, 0, sizeof(payload));
    payload.flags = battery->flags;
    payload.percent = battery->percent;
    payload.voltage_mv = battery->voltage_mv;
    payload.current_ma = battery->current_ma;
    payload.temperature_deci_c = battery->temperature_deci_c;
    memset(event, 0, sizeof(*event));
    event->service = REP_SVC_POWER;
    event->kind = REP_POWER_EVENT_BATTERY;
    event->revision = battery->revision;
    event->monotonic_us = posted_us;
    event->payload_length = sizeof(payload);
    memcpy(event->data, &payload, sizeof(payload));
}
