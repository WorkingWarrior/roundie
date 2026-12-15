#include "roundie_motion_sampler.h"

#include <stddef.h>

static uint32_t backoff(uint32_t retry_ms)
{
    if (retry_ms == 0) {
        return ROUNDIE_MOTION_RETRY_MIN_MS;
    }
    if (retry_ms * 2U < ROUNDIE_MOTION_RETRY_MAX_MS) {
        return retry_ms * 2U;
    }
    return ROUNDIE_MOTION_RETRY_MAX_MS;
}

void roundie_motion_sampler_init(roundie_motion_sampler_t *sampler)
{
    sampler->run_sensors = 0;
    sampler->run_period_us = 0;
    sampler->running = false;
    sampler->read_failed = false;
    sampler->retry_ms = 0;
}

bool roundie_motion_sampler_differs(const roundie_motion_sampler_t *sampler, uint32_t sensors, uint32_t period_us)
{
    return sensors != sampler->run_sensors || period_us != sampler->run_period_us;
}

uint32_t roundie_motion_sampler_applied(roundie_motion_sampler_t *sampler, uint32_t sensors, uint32_t period_us,
                                        bool ok)
{
    sampler->running = sensors != 0 && ok;
    sampler->read_failed = false;
    if (!ok) {
        /* E5b.1 (start) and E5b.2 (stop): recorded as served, a failed start
         * left the service without samples for every later subscription with
         * the same demand, and a failed stop left the sensor powered.
         * UINT32_MAX makes every demand differ, so it is applied again. */
        sampler->run_sensors = UINT32_MAX;
        sampler->run_period_us = 0;
        sampler->retry_ms = backoff(sampler->retry_ms);
        return sampler->retry_ms;
    }
    sampler->run_sensors = sensors;
    sampler->run_period_us = period_us;
    sampler->retry_ms = 0;
    return 0;
}

uint32_t roundie_motion_sampler_read_done(roundie_motion_sampler_t *sampler, roundie_motion_read_t result)
{
    if (result == ROUNDIE_MOTION_READ_OK) {
        sampler->retry_ms = 0;
        return 0;
    }
    sampler->read_failed = true;
    if (result == ROUNDIE_MOTION_READ_NOT_RUNNING) {
        /* E5b.2: the driver's own restart (frozen outputs) failed and left the
         * sensor stopped; every later read would fail while the demand is
         * unchanged. Served nothing: the next pass starts it again. */
        sampler->running = false;
        sampler->run_sensors = UINT32_MAX;
        sampler->run_period_us = 0;
    }
    sampler->retry_ms = backoff(sampler->retry_ms);
    return sampler->retry_ms;
}
