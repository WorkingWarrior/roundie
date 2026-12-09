/* Pure state of the ABI 4 motion service (motion4_state.h). */
#include <string.h>
#include "motion4_state.h"

#define KNOWN_SENSORS (REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO)

void rep4_motion_configure(rep4_motion_t *motion, const roundie_elf_motion_config_t *config)
{
    memset(motion, 0, sizeof(*motion));
    motion->info.struct_size = sizeof(motion->info);
    motion->info.sensors = config->sensors & KNOWN_SENSORS;
    motion->info.period_min_us = config->period_min_us;
    motion->info.period_max_us = config->period_max_us;
    motion->info.accel_range_mg = config->accel_range_mg;
    motion->info.gyro_range_dps = (config->sensors & REP_MOTION_SENSOR_GYRO) != 0 ? config->gyro_range_dps : 0;
}

int32_t rep4_motion_admit(rep4_motion_t *motion, uint32_t sensors, uint32_t period_us, bool open,
                          uint32_t *granted_us)
{
    *granted_us = 0;
    if (sensors == 0 || (sensors & ~KNOWN_SENSORS) != 0 || period_us == 0) {
        return REP_ERR_INVALID;
    }
    if ((sensors & ~motion->info.sensors) != 0) {
        return REP_ERR_UNSUPPORTED;
    }
    if (motion->held && !open) {
        rep4_motion_release(motion);
    }
    if (motion->held) {
        return REP_ERR_BUSY;
    }
    uint32_t granted = period_us;
    if (granted < motion->info.period_min_us) {
        granted = motion->info.period_min_us;
    }
    if (granted > motion->info.period_max_us) {
        granted = motion->info.period_max_us;
    }
    *granted_us = granted;
    return REP_OK;
}

void rep4_motion_hold(rep4_motion_t *motion, uint32_t instance, rep_handle_t handle, uint32_t sensors,
                      uint32_t period_us)
{
    motion->held = true;
    motion->instance = instance;
    motion->handle = handle;
    motion->sensors = sensors;
    motion->period_us = period_us;
    motion->paused = false;
    motion->gap = false;
    motion->latest_valid = false;
    memset(&motion->latest, 0, sizeof(motion->latest));
}

void rep4_motion_release(rep4_motion_t *motion)
{
    motion->held = false;
    motion->instance = 0;
    motion->handle = 0;
    motion->sensors = 0;
    motion->period_us = 0;
    motion->paused = false;
    motion->gap = false;
    motion->latest_valid = false;
    memset(&motion->latest, 0, sizeof(motion->latest));
}

void rep4_motion_pause(rep4_motion_t *motion, bool paused)
{
    if (!motion->held) {
        return;
    }
    if (motion->paused && !paused) {
        motion->gap = true;
    }
    motion->paused = paused;
}

uint32_t rep4_motion_demand(rep4_motion_t *motion, bool open, uint32_t *period_us)
{
    *period_us = 0;
    if (motion->held && !open) {
        rep4_motion_release(motion);
    }
    if (!motion->held || motion->paused) {
        return 0;
    }
    *period_us = motion->period_us;
    return motion->sensors;
}

bool rep4_motion_sample(rep4_motion_t *motion, const roundie_elf_motion_sample_t *sample, rep_event_v4_t *event)
{
    if (!motion->held || motion->paused) {
        return false;
    }
    rep_motion_sample_t latest;
    memset(&latest, 0, sizeof(latest));
    latest.struct_size = sizeof(latest);
    if ((motion->sensors & REP_MOTION_SENSOR_ACCEL) != 0 && sample->accel_valid) {
        latest.flags |= REP_MOTION_ACCEL_VALID;
        memcpy(latest.accel_mg, sample->accel_mg, sizeof(latest.accel_mg));
    }
    if ((motion->sensors & REP_MOTION_SENSOR_GYRO) != 0 && sample->gyro_valid) {
        latest.flags |= REP_MOTION_GYRO_VALID;
        memcpy(latest.gyro_ddps, sample->gyro_ddps, sizeof(latest.gyro_ddps));
    }
    if (latest.flags == 0) {
        return false;
    }
    motion->sequence++;
    latest.sequence = motion->sequence;
    latest.period_us = motion->period_us;
    latest.sampled_us = sample->sampled_us > 0 ? (uint64_t)sample->sampled_us : 0;
    motion->latest = latest;
    motion->latest_valid = true;

    rep_motion_sample_event_t payload;
    memset(&payload, 0, sizeof(payload));
    memcpy(payload.accel_mg, latest.accel_mg, sizeof(payload.accel_mg));
    memcpy(payload.gyro_ddps, latest.gyro_ddps, sizeof(payload.gyro_ddps));
    payload.flags = latest.flags;
    payload.period_us = latest.period_us;
    memset(event, 0, sizeof(*event));
    event->service = REP_SVC_MOTION;
    event->kind = REP_MOTION_EVENT_SAMPLE;
    event->revision = latest.sequence;
    event->monotonic_us = latest.sampled_us;
    if (motion->gap) {
        event->flags |= REP_EVENT_F_GAP;
        motion->gap = false;
    }
    event->payload_length = sizeof(payload);
    memcpy(event->data, &payload, sizeof(payload));
    return true;
}
