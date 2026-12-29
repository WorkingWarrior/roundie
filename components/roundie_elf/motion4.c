/* ABI 4 motion service v1 (docs/device-services.md section 12.9).
 *
 * The board's sampler task (main.c) asks roundie_elf_motion4_demand() what to
 * run, reads the sensor at the granted period and passes neutral samples,
 * already in the screen's frame, to roundie_elf_motion4_update(). Nothing here
 * knows the chip or the board; no call from an application reaches the
 * sensor. */
#include <string.h>
#include "manager_private.h"
#include "motion4_state.h"
#include "rep4_struct.h"
#include "roundie_trace.h"

#define MOTION_TOPIC 1U

static roundie_lock_t motion_lock = ROUNDIE_LOCK_INITIALIZER;
static rep4_motion_t motion;
static void (*demand_changed)(void);

static void motion4_pause(bool paused);
static void motion4_stopped(void);

static void motion4_suspended(void)
{
    motion4_pause(true);
}

static void motion4_resumed(void)
{
    motion4_pause(false);
}

static const roundie_elf_service_ops_t motion4_ops = {motion4_stopped, motion4_suspended, motion4_resumed, NULL, NULL};

void roundie_elf_motion4_configure(const roundie_elf_motion_config_t *config)
{
    rep4_motion_t configured;
    rep4_motion_configure(&configured, config);
    if (configured.info.sensors == 0) {
        return;
    }
    uint32_t features = 0;
    if ((configured.info.sensors & REP_MOTION_SENSOR_ACCEL) != 0) {
        features |= REP_MOTION_F_ACCEL;
    }
    if ((configured.info.sensors & REP_MOTION_SENSOR_GYRO) != 0) {
        features |= REP_MOTION_F_GYRO;
    }
    if (roundie_elf_service_add(REP_SVC_MOTION, 0, features, &roundie_elf_motion4_table, &motion4_ops)) {
        motion = configured;
        demand_changed = config->demand_changed;
    }
}

static bool subscription_open(void)
{
    return roundie_elf_sub_count(REP_SVC_MOTION, MOTION_TOPIC) != 0;
}

uint32_t roundie_elf_motion4_demand(uint32_t *period_us)
{
    /* Counted under motion_lock (lock order: motion_lock, then the runtime
     * lock), so a subscription granted meanwhile is never taken for closed. */
    roundie_lock(&motion_lock);
    uint32_t sensors = rep4_motion_demand(&motion, subscription_open(), period_us);
    roundie_unlock(&motion_lock);
    return sensors;
}

void roundie_elf_motion4_update(const roundie_elf_motion_sample_t *sample)
{
    /* The wake (a semaphore give) follows the unlock: no FreeRTOS call in a
     * critical section (ESP-IDF freertos_idf.rst). */
    rep_event_v4_t event;
    bool wake = false;
    ROUNDIE_TRACE_BEGIN(ROUNDIE_TRACE_MOTION_LOCK);
    roundie_lock(&motion_lock);
    if (rep4_motion_sample(&motion, sample, &event)) {
        wake = roundie_elf_sub_post_deferred(REP_SVC_MOTION, MOTION_TOPIC, &event);
    }
    roundie_unlock(&motion_lock);
    ROUNDIE_TRACE_END(ROUNDIE_TRACE_MOTION_LOCK);
    if (wake) {
        roundie_elf_wake();
    }
}

/* Executor: true after on_suspend, false before on_resume; the sensor stops
 * while paused. The sampler is told either way, so it stops the sensor now
 * rather than at the end of its current period (EABI-F D1). */
static void motion4_pause(bool paused)
{
    /* demand_changed notifies the sampler task: after the unlock, like every
     * FreeRTOS call. The sampler rereads the demand under motion_lock. */
    roundie_lock(&motion_lock);
    rep4_motion_pause(&motion, paused);
    bool notify = motion.held && demand_changed != NULL;
    roundie_unlock(&motion_lock);
    if (notify) {
        demand_changed();
    }
}

/* Executor, after the core closed the instance's handles: a held
 * subscription is closed now, so the sampler rereads the demand (and
 * releases it) at once instead of at its next period. */
static void motion4_stopped(void)
{
    roundie_lock(&motion_lock);
    bool notify = motion.held && demand_changed != NULL;
    roundie_unlock(&motion_lock);
    if (notify) {
        demand_changed();
    }
}

static int32_t motion_describe(uint32_t instance, rep_motion_info_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    int32_t written = rep4_struct_write(out, sizeof(motion.info), &motion.info, sizeof(motion.info));
    return written < 0 ? written : REP_OK;
}

static int32_t motion_subscribe(uint32_t instance, uint32_t sensors, uint32_t period_us, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    rep_handle_t handle = 0;
    uint32_t granted = 0;
    roundie_lock(&motion_lock);
    result = rep4_motion_admit(&motion, sensors, period_us, subscription_open(), &granted);
    if (result == REP_OK) {
        result = roundie_elf_sub_open(instance, REP_SVC_MOTION, MOTION_TOPIC, &handle);
    }
    if (result == REP_OK) {
        rep4_motion_hold(&motion, instance, handle, sensors, granted);
    }
    roundie_unlock(&motion_lock);
    if (result == REP_OK && demand_changed != NULL) {
        demand_changed();
    }
    *out = handle;
    return result;
}

static int32_t motion_latest(uint32_t instance, rep_motion_sample_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    /* A read: allowed while stopping, when the subscription is closed and
     * the answer is UNAVAILABLE, as without one. */
    rep_motion_sample_t latest;
    memset(&latest, 0, sizeof(latest));
    latest.struct_size = sizeof(latest);
    roundie_lock(&motion_lock);
    bool available = motion.held && subscription_open() && motion.instance == instance && motion.latest_valid;
    if (available) {
        latest = motion.latest;
    }
    roundie_unlock(&motion_lock);
    int32_t written = rep4_struct_write(out, sizeof(latest), &latest, sizeof(latest));
    if (written < 0) {
        return written;
    }
    return available ? REP_OK : REP_ERR_UNAVAILABLE;
}

const rep_motion_service_v1_t roundie_elf_motion4_table = {
    {REP_SVC_MOTION, 1, 0, sizeof(rep_motion_service_v1_t), 0},
    motion_describe,
    motion_subscribe,
    motion_latest,
};
