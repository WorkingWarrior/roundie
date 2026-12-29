/* ABI 4 power service v1 (docs/device-services.md section 12.10).
 *
 * The board's sensor task samples the battery and passes a neutral sample to
 * roundie_elf_power4_update(); this file derives the reported state (flags,
 * hysteresis, dead bands), keeps the latest one and posts it to the
 * subscriptions. Applications only read the copy: no call reaches the
 * hardware, and nothing here knows the board. */
#include <stdatomic.h>
#include <string.h>
#include "manager_private.h"
#include "power4_lease.h"
#include "power4_state.h"
#include "rep4_struct.h"
#include "rep/rep4_power.h"

static roundie_lock_t power_lock = ROUNDIE_LOCK_INITIALIZER;
static rep4_power_state_t power_state;
static uint32_t power_features;
static rep4_leases_t leases; /* minor 1, under power_lock */
/* E5b.2: roundie_elf_power4_set_gui_wake(); called after a grant, no lock held. */
static void (*_Atomic gui_wake)(void);

void roundie_elf_power4_set_gui_wake(void (*wake)(void))
{
    atomic_store(&gui_wake, wake);
}

static void power4_end(uint16_t reason);

static void power4_stopped(void)
{
    power4_end(REP_POWER_LEASE_STOPPED);
}

static void power4_suspended(void)
{
    power4_end(REP_POWER_LEASE_SUSPENDED);
}

static const roundie_elf_service_ops_t power4_ops = {power4_stopped, power4_suspended, NULL, NULL, NULL};

void roundie_elf_power4_configure(uint32_t features)
{
    if (features != 0 && roundie_elf_service_add(REP_SVC_POWER, 1, features, &roundie_elf_power4_table, &power4_ops)) {
        power_features = features;
    }
}

static uint32_t battery_flags_locked(void)
{
    return power_state.available ? power_state.reported.flags : 0;
}

/* Under power_lock (lock order: power_lock, then the runtime lock): delivers
 * the end of each lease in `ends` and frees its slot. A lease the instance
 * already released (closed: DETACHED) or lost at stop is freed by the same
 * finish, without an event. Returns whether the executor needs a wake, which
 * the caller gives after its unlock (roundie_elf_op_finish_deferred). */
static bool end_leases_locked(const rep4_lease_end_t *ends, uint32_t count)
{
    bool wake = false;
    for (uint32_t i = 0; i < count; i++) {
        rep_power_lease_end_t payload;
        rep4_lease_end_payload(ends[i].index, ends[i].reason, &payload);
        uint32_t token = leases.leases[ends[i].index].token;
        if (roundie_elf_op_finish_deferred(token, ends[i].status, 0, &payload, sizeof(payload)) == REP_OK) {
            wake = true;
        }
        rep4_lease_clear(&leases, ends[i].index);
    }
    return wake;
}

/* Under power_lock: frees the leases whose handle the application closed
 * (the operation is no longer RUNNING), so a renewal of a closed handle is
 * stale and a new acquisition is not refused as BUSY. */
static bool reap_released_locked(void)
{
    bool wake = false;
    for (uint32_t i = 0; i < REP4_LEASE_KINDS; i++) {
        uint32_t token = leases.leases[i].token;
        if (token != 0 && !roundie_elf_op_running(token)) {
            rep4_lease_end_t released = {i, REP_ERR_CANCELLED, REP_POWER_LEASE_STOPPED};
            if (end_leases_locked(&released, 1)) {
                wake = true;
            }
        }
    }
    return wake;
}

void roundie_elf_power4_begin(uint32_t instance)
{
    roundie_lock(&power_lock);
    rep4_lease_begin(&leases, instance);
    roundie_unlock(&power_lock);
}

/* Executor, outside the runtime lock: the instance's leases end. */
static void power4_end(uint16_t reason)
{
    rep4_lease_end_t ends[REP4_LEASE_KINDS];
    int32_t status = reason == REP_POWER_LEASE_STOPPED ? REP_ERR_STOPPING : REP_ERR_UNAVAILABLE;
    roundie_lock(&power_lock);
    uint32_t count = rep4_lease_all(&leases, status, reason, ends);
    bool wake = end_leases_locked(ends, count);
    roundie_unlock(&power_lock);
    if (wake) {
        roundie_elf_wake();
    }
}

void roundie_elf_power4_poll(int64_t now_us, uint8_t user_brightness, roundie_elf_power_effects_t *out)
{
    rep4_lease_end_t ends[REP4_LEASE_KINDS];
    roundie_lock(&power_lock);
    uint32_t count = rep4_lease_user_brightness(&leases, user_brightness, ends);
    bool wake = end_leases_locked(ends, count);
    if (reap_released_locked()) {
        wake = true;
    }
    uint32_t flags = battery_flags_locked();
    count = rep4_lease_due(&leases, now_us, flags, ends);
    if (end_leases_locked(ends, count)) {
        wake = true;
    }
    rep4_lease_effects_t effects;
    rep4_lease_effects(&leases, flags, user_brightness, &effects);
    roundie_unlock(&power_lock);
    if (wake) {
        roundie_elf_wake();
    }
    out->keep_on = effects.keep_on;
    out->brightness_set = effects.brightness_set;
    out->brightness = effects.brightness;
}

int64_t roundie_elf_power4_next_poll(int64_t now_us)
{
    int64_t next = INT64_MAX;
    roundie_lock(&power_lock);
    for (uint32_t i = 0; i < REP4_LEASE_KINDS; i++) {
        if (leases.leases[i].token == 0) {
            continue;
        }
        int64_t expiry = rep4_lease_deadline(&leases, i);
        int64_t reap = now_us + ROUNDIE_ELF_POWER4_REAP_US;
        int64_t due = expiry < reap ? expiry : reap;
        if (due < next) {
            next = due;
        }
    }
    roundie_unlock(&power_lock);
    return next;
}

void roundie_elf_power4_user(int64_t now_us, uint32_t actions)
{
    rep4_lease_end_t ends[REP4_LEASE_KINDS];
    roundie_lock(&power_lock);
    rep4_lease_input(&leases, now_us);
    uint32_t count = 0;
    if ((actions & ROUNDIE_ELF_USER_SCREEN_OFF) != 0) {
        count = rep4_lease_user(&leases, 1U << REP_POWER_LEASE_KEEP_SCREEN_ON, ends);
    }
    bool wake = end_leases_locked(ends, count);
    roundie_unlock(&power_lock);
    if (wake) {
        roundie_elf_wake();
    }
}

void roundie_elf_power4_update(const roundie_elf_power_sample_t *sample)
{
    /* Posted under power_lock, so a subscription's first event (posted under
     * it too) can never overwrite a newer state. Lock order: power_lock, then
     * the runtime lock. The wake follows the unlock. */
    bool wake = false;
    roundie_lock(&power_lock);
    bool changed = rep4_power_update(&power_state, sample);
    if (changed && power_state.available) {
        rep_event_v4_t event;
        rep4_power_event(&power_state.reported, (uint64_t)roundie_time_us(), &event);
        wake = roundie_elf_sub_post_deferred(REP_SVC_POWER, REP_POWER_TOPIC_BATTERY, &event);
    }
    roundie_unlock(&power_lock);
    if (wake) {
        roundie_elf_wake();
    }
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
    bool wake = false;
    roundie_lock(&power_lock);
    int32_t result = roundie_elf_sub_open(instance, REP_SVC_POWER, (uint16_t)topic, &handle);
    if (result == REP_OK && power_state.available) {
        /* The current state follows at once (header: first event). */
        rep_event_v4_t event;
        rep4_power_event(&power_state.reported, (uint64_t)roundie_time_us(), &event);
        wake = roundie_elf_sub_post_handle_deferred(handle, &event);
    }
    roundie_unlock(&power_lock);
    if (wake) {
        roundie_elf_wake();
    }
    *out = handle;
    return result;
}

static int32_t power_acquire_lease(uint32_t instance, uint32_t kind, uint32_t value, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    roundie_lock(&power_lock);
    bool wake = reap_released_locked();
    result = rep4_lease_admit(&leases, instance, kind, value, power_features, battery_flags_locked());
    rep_handle_t handle = 0;
    uint32_t token = 0;
    if (result == REP_OK) {
        result = roundie_elf_op_submit(instance, REP_SVC_POWER, &handle, &token);
    }
    if (result == REP_OK) {
        /* A lease runs until it ends: begun at once, finished by power4. */
        bool detached = false;
        result = roundie_elf_op_begin(token, &detached);
        if (result == REP_OK) {
            rep4_lease_grant(&leases, instance, kind, value, token, handle, roundie_time_us());
        } else {
            if (roundie_elf_op_finish_deferred(token, REP_ERR_CANCELLED, 0, NULL, 0) == REP_OK) {
                wake = true;
            }
            handle = 0;
        }
    }
    roundie_unlock(&power_lock);
    if (wake) {
        roundie_elf_wake();
    }
    if (result == REP_OK) {
        /* E5b.2: the GUI applies a lease in roundie_elf_power4_poll(); with no
         * lease held it has no deadline for that, so the grant wakes it. */
        void (*gui)(void) = atomic_load(&gui_wake);
        if (gui != NULL) {
            gui();
        }
    }
    *out = handle;
    return result;
}

static int32_t power_renew_lease(uint32_t instance, rep_handle_t lease)
{
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    roundie_lock(&power_lock);
    reap_released_locked();
    result = rep4_lease_renew(&leases, instance, lease, roundie_time_us());
    roundie_unlock(&power_lock);
    return result;
}

const rep_power_service_v1_t roundie_elf_power4_table = {
    {REP_SVC_POWER, 1, 1, sizeof(rep_power_service_v1_t), 0},
    power_battery,
    power_subscribe,
    power_acquire_lease,
    power_renew_lease,
};
