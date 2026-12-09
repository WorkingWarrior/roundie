#pragma once
/* Motion sensor types of the board interface (roundie_board.h), without IDF
 * dependencies so the pure conversion code builds on the host. */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool accel_valid;
    bool gyro_valid;
    int16_t accel_mg[3];
    int16_t gyro_ddps[3]; /* 0.1 degree per second */
} roundie_motion_reading_t;

typedef struct {
    bool gyro;
    uint32_t period_min_us;
    uint32_t period_max_us;
    uint16_t accel_range_mg;
    uint16_t gyro_range_dps;
} roundie_motion_limits_t;
