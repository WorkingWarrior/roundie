/* Pure lease policy of the ABI 4 power service, minor 1 (section 11). */
#include <string.h>
#include "power4_lease.h"

static bool battery_low_on_battery(uint32_t flags)
{
    return (flags & REP_POWER_LOW) != 0 && (flags & REP_POWER_CHARGING) == 0;
}

static uint32_t feature_of(uint32_t kind)
{
    if (kind == REP_POWER_LEASE_KEEP_SCREEN_ON) {
        return REP_POWER_F_LEASE_KEEP_SCREEN_ON;
    }
    return REP_POWER_F_LEASE_BRIGHTNESS;
}

/* Battery policy (section 11.2, proposal; thresholds PENDING): CRITICAL ends
 * every lease, LOW without charging ends keep-on. */
static bool battery_refuses(uint32_t kind, uint32_t flags)
{
    if ((flags & REP_POWER_CRITICAL) != 0) {
        return true;
    }
    return kind == REP_POWER_LEASE_KEEP_SCREEN_ON && battery_low_on_battery(flags);
}

void rep4_lease_begin(rep4_leases_t *leases, uint32_t instance)
{
    if (leases->instance != instance) {
        leases->instance = instance;
        leases->denied = 0;
    }
}

int32_t rep4_lease_admit(rep4_leases_t *leases, uint32_t instance, uint32_t kind, uint32_t value,
                         uint32_t features, uint32_t battery_flags)
{
    if (kind == REP_POWER_LEASE_KEEP_SCREEN_ON) {
        if (value != 0) {
            return REP_ERR_INVALID;
        }
    } else if (kind == REP_POWER_LEASE_BRIGHTNESS) {
        if (value < 1 || value > 100) {
            return REP_ERR_INVALID;
        }
    } else {
        return REP_ERR_INVALID;
    }
    if ((features & feature_of(kind)) == 0) {
        return REP_ERR_UNSUPPORTED;
    }
    rep4_lease_begin(leases, instance);
    if (leases->leases[kind - 1].token != 0) {
        return REP_ERR_BUSY;
    }
    if ((leases->denied & (1U << kind)) != 0) {
        return REP_ERR_DENIED;
    }
    if (battery_refuses(kind, battery_flags)) {
        return REP_ERR_UNAVAILABLE;
    }
    return REP_OK;
}

void rep4_lease_grant(rep4_leases_t *leases, uint32_t instance, uint32_t kind, uint32_t value, uint32_t token,
                      rep_handle_t handle, int64_t now_us)
{
    rep4_lease_t *lease = &leases->leases[kind - 1];
    lease->token = token;
    lease->handle = handle;
    lease->instance = instance;
    lease->value = (uint8_t)value;
    lease->acquired_us = now_us;
    lease->renewed_us = now_us;
}

int32_t rep4_lease_renew(rep4_leases_t *leases, uint32_t instance, rep_handle_t handle, int64_t now_us)
{
    for (uint32_t i = 0; i < REP4_LEASE_KINDS; i++) {
        rep4_lease_t *lease = &leases->leases[i];
        if (lease->token != 0 && handle != 0 && lease->handle == handle && lease->instance == instance) {
            lease->renewed_us = now_us;
            return REP_OK;
        }
    }
    return REP_ERR_STALE;
}

int64_t rep4_lease_deadline(const rep4_leases_t *leases, uint32_t index)
{
    const rep4_lease_t *lease = &leases->leases[index];
    int64_t granted = lease->renewed_us + (int64_t)REP_POWER_LEASE_GRANT_US;
    /* Continuous holding without user input is capped: counted from the
     * later of the acquisition and the last input. */
    int64_t since = lease->acquired_us;
    if (leases->last_input_us > since) {
        since = leases->last_input_us;
    }
    int64_t capped = since + (int64_t)REP_POWER_LEASE_CAP_US;
    return granted < capped ? granted : capped;
}

void rep4_lease_input(rep4_leases_t *leases, int64_t now_us)
{
    leases->last_input_us = now_us;
}

uint32_t rep4_lease_user(rep4_leases_t *leases, uint32_t kinds, rep4_lease_end_t ends[REP4_LEASE_KINDS])
{
    uint32_t count = 0;
    leases->denied |= kinds;
    for (uint32_t i = 0; i < REP4_LEASE_KINDS; i++) {
        if (leases->leases[i].token != 0 && (kinds & (1U << (i + 1))) != 0) {
            ends[count] = (rep4_lease_end_t){i, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_USER};
            count++;
        }
    }
    return count;
}

uint32_t rep4_lease_user_brightness(rep4_leases_t *leases, uint8_t percent,
                                    rep4_lease_end_t ends[REP4_LEASE_KINDS])
{
    bool changed = leases->user_known && percent != leases->user_brightness;
    leases->user_known = true;
    leases->user_brightness = percent;
    if (!changed) {
        return 0;
    }
    return rep4_lease_user(leases, 1U << REP_POWER_LEASE_BRIGHTNESS, ends);
}

uint32_t rep4_lease_due(const rep4_leases_t *leases, int64_t now_us, uint32_t battery_flags,
                        rep4_lease_end_t ends[REP4_LEASE_KINDS])
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < REP4_LEASE_KINDS; i++) {
        if (leases->leases[i].token == 0) {
            continue;
        }
        if (battery_refuses(i + 1, battery_flags)) {
            ends[count] = (rep4_lease_end_t){i, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_BATTERY};
            count++;
        } else if (now_us >= rep4_lease_deadline(leases, i)) {
            ends[count] = (rep4_lease_end_t){i, REP_ERR_TIMEOUT, REP_POWER_LEASE_EXPIRED};
            count++;
        }
    }
    return count;
}

uint32_t rep4_lease_all(const rep4_leases_t *leases, int32_t status, uint16_t reason,
                        rep4_lease_end_t ends[REP4_LEASE_KINDS])
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < REP4_LEASE_KINDS; i++) {
        if (leases->leases[i].token != 0) {
            ends[count] = (rep4_lease_end_t){i, status, reason};
            count++;
        }
    }
    return count;
}

void rep4_lease_clear(rep4_leases_t *leases, uint32_t index)
{
    memset(&leases->leases[index], 0, sizeof(leases->leases[index]));
}

void rep4_lease_effects(const rep4_leases_t *leases, uint32_t battery_flags, uint8_t user_brightness,
                        rep4_lease_effects_t *out)
{
    memset(out, 0, sizeof(*out));
    out->keep_on = leases->leases[REP_POWER_LEASE_KEEP_SCREEN_ON - 1].token != 0;
    const rep4_lease_t *brightness = &leases->leases[REP_POWER_LEASE_BRIGHTNESS - 1];
    if (brightness->token != 0) {
        out->brightness_set = true;
        out->brightness = brightness->value;
        /* On a low battery the application may dim, not brighten. */
        if (battery_low_on_battery(battery_flags) && out->brightness > user_brightness) {
            out->brightness = user_brightness;
        }
    }
}

void rep4_lease_end_payload(uint32_t index, uint16_t reason, rep_power_lease_end_t *out)
{
    memset(out, 0, sizeof(*out));
    out->kind = (uint16_t)(index + 1);
    out->reason = reason;
}
