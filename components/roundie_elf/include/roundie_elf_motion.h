#pragma once
/* Board-neutral input of the ABI 4 motion service (motion4.c, section 12.9).
 * No ESP-IDF dependency: the pure state logic is host-tested. */
#include <stdbool.h>
#include <stdint.h>

/* What the board's motion sensor offers, in the screen's frame. */
typedef struct {
    uint32_t sensors;        /* REP_MOTION_SENSOR_* (rep/rep4_motion.h) */
    uint32_t period_min_us;
    uint32_t period_max_us;
    uint16_t accel_range_mg;
    uint16_t gyro_range_dps;
    /* Called (any task, under the service lock: it must only signal) when
     * the demand may have grown, so the sampler can leave its idle wait. */
    void (*demand_changed)(void);
} roundie_elf_motion_config_t;

/* One reading, already rotated into the screen's frame (+x right, +y up,
 * +z out of the screen). */
typedef struct {
    bool accel_valid;
    bool gyro_valid;
    int16_t accel_mg[3];
    int16_t gyro_ddps[3];  /* 0.1 degree per second */
    int64_t sampled_us;    /* roundie_time_us() of the reading */
} roundie_elf_motion_sample_t;

/* Once at boot, before any application; sensors 0 leaves the service ABSENT. */
void roundie_elf_motion4_configure(const roundie_elf_motion_config_t *config);
/* The sampler: the sensors to run (0: none, stop the sensor and wait for
 * demand_changed) and the granted period. */
uint32_t roundie_elf_motion4_demand(uint32_t *period_us);
/* The sampler, after each reading: posts it to the subscription. */
void roundie_elf_motion4_update(const roundie_elf_motion_sample_t *sample);
