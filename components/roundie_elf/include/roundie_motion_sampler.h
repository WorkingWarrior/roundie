#pragma once
/* Decisions of the motion sampler task (main/main.c, E5b.2): when to start
 * or stop the sensor, and how long to wait after a failure. No ESP-IDF or
 * FreeRTOS dependency: host-tested (tests/test_rep4_motion.c). The task
 * performs the I2C work and the waits; this state only decides.
 *
 * Loop of the task:
 *   sensors = demand
 *   if roundie_motion_sampler_differs(): start (sensors != 0) or stop, then
 *       wait = roundie_motion_sampler_applied(); if wait > 0: wait for it
 *       or a demand change, and begin again
 *   if not running: wait for a demand change, without a timeout
 *   read; wait = roundie_motion_sampler_read_done(); if wait > 0: wait for
 *   it or a demand change, else the sample period (no catch-up). */
#include <stdbool.h>
#include <stdint.h>

#define ROUNDIE_MOTION_RETRY_MIN_MS 100U
#define ROUNDIE_MOTION_RETRY_MAX_MS 1000U

typedef enum {
    ROUNDIE_MOTION_READ_OK,
    ROUNDIE_MOTION_READ_FAILED,      /* a transfer failed; the sensor still runs */
    ROUNDIE_MOTION_READ_NOT_RUNNING, /* the driver stopped the sensor (a failed internal restart) */
} roundie_motion_read_t;

typedef struct {
    uint32_t run_sensors;   /* the demand last served; UINT32_MAX: none, start or stop again */
    uint32_t run_period_us;
    bool running;           /* the sensor runs: read it */
    bool read_failed;       /* a failure was already logged in this run */
    uint32_t retry_ms;      /* the last backoff, 0 after a success */
} roundie_motion_sampler_t;

/* The sensor is stopped and no demand is served. */
void roundie_motion_sampler_init(roundie_motion_sampler_t *sampler);
/* Whether the demand differs from what is served: start or stop now. */
bool roundie_motion_sampler_differs(const roundie_motion_sampler_t *sampler, uint32_t sensors, uint32_t period_us);
/* After the start (sensors != 0) or stop (sensors == 0) for this demand.
 * Returns how long to wait before the next attempt (0: none). A failed
 * start or stop is retried with the backoff while the demand lasts. */
uint32_t roundie_motion_sampler_applied(roundie_motion_sampler_t *sampler, uint32_t sensors, uint32_t period_us,
                                        bool ok);
/* After a read. Returns how long to wait (0: the sample period). A sensor
 * the driver stopped is started again, after the backoff. */
uint32_t roundie_motion_sampler_read_done(roundie_motion_sampler_t *sampler, roundie_motion_read_t result);
