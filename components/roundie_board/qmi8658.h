#pragma once
/* QMI8658 6-axis IMU on the shared I2C master (both boards, address 0x6B).
 * Register values and timings follow the QMI8658A datasheet rev A (QST,
 * 2022): the 1.85B's chip reads REVISION_ID 0x7C, the A's value (the C
 * datasheet gives 0x79 and other timings), docs/device-services.md 12.9. */
#include <stdbool.h>
#include <stdint.h>
#include "roundie_motion.h"

#define QMI8658_ADDRESS 0x6B
#define QMI8658_ACCEL_RANGE_MG 8000U  /* +/- 8 g */
#define QMI8658_GYRO_RANGE_DPS 512U   /* +/- 512 degree per second */
#define QMI8658_PERIOD_MIN_US 20000U  /* 50 Hz: a read holds the 100 kHz bus 2.2 ms (1.85B) */
#define QMI8658_PERIOD_MAX_US 1000000U
/* Datasheet tables 7-8 and section 7.4: from a software reset to the first
 * write (system turn-on time, at most 15 ms). */
#define QMI8658_RESET_US 15000

/* Where each screen axis (x right, y up, z out of the screen) comes from:
 * the chip axis 0..2 and a sign. */
typedef struct {
    uint8_t source[3];
    int8_t sign[3];
} qmi8658_axes_t;

/* Pure: output data rate code (CTRL2/CTRL3 bits 3..0) for a sampling period,
 * at least two output samples per read. */
uint8_t qmi8658_rate_code(uint32_t period_us);
/* Pure: from enabling the sensors to the first correct output (datasheet
 * tables 7-8: accelerometer 3 ms + 3/ODR, gyroscope 150 ms + 3/ODR; with
 * the gyroscope on, the gyroscope's output rate applies to both). */
uint32_t qmi8658_settle_us(bool gyro, uint8_t rate_code);

/* E5b.2: after a start with the gyroscope, the first outputs past the
 * settling time can carry aDA without gDA (1.85B: STATUS0 0x01 at the first
 * read, 45 ms after settling, then the output counter restarts). They are
 * held back until the first output with gDA, for at most
 * QMI8658_GYRO_START_LIMIT_US after settling, so a gyroscope that never
 * starts is still reported as samples without REP_MOTION_GYRO_VALID. */
#define QMI8658_GYRO_START_LIMIT_US 500000
bool qmi8658_hold_for_gyro(bool gyro_started, bool gyro_valid, int64_t since_settled_us);
/* One read: STATUSINT (0x2D) to the last gyroscope byte (20 bytes); the
 * axes start at QMI8658_BLOCK_DATA (AX_L, 0x35). */
#define QMI8658_BLOCK_BYTES 20U
#define QMI8658_BLOCK_DATA 8U
/* Pure: the block to the screen frame (accel x, y, z, then gyro x, y, z,
 * little endian). Without STATUSINT Avail (a locked sample) and the STATUS0
 * data-available flag the reading is not new: invalid. An all-zero acceleration (no conversion yet) is invalid too. */
void qmi8658_convert(const uint8_t block[QMI8658_BLOCK_BYTES], bool gyro, const qmi8658_axes_t *axes,
                     roundie_motion_reading_t *out);
/* Pure: the block's sample time stamp, the chip's output counter (24 bits,
 * circular, datasheet section 5.6). An unchanged value means no new output. */
uint32_t qmi8658_timestamp(const uint8_t block[QMI8658_BLOCK_BYTES]);
/* Pure: all three gyro words are 0x8000. That is the signature of the open
 * E5b.2 `gyro-rest` failure (-5120 ddps on every axis and sample); whether
 * the chip or the read path produces it is not established. Used only to
 * record the raw block: the reading is still published (no masking). */
bool qmi8658_gyro_fill(const uint8_t block[QMI8658_BLOCK_BYTES]);

#ifdef ESP_PLATFORM
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    i2c_master_dev_handle_t device;
    qmi8658_axes_t axes;
    bool present;
    bool running;
    bool gyro;
    uint32_t period_us;
    bool configured;     /* CTRL1 written after the reset */
    bool powered_down;   /* CTRL1 SensorDisable set */
    bool primed;         /* the accelerometer ran once since the reset */
    bool gating_off;     /* AHB clock gating disabled for the locking read */
    int64_t reset_us;    /* esp_timer time of the software reset */
    int64_t settled_us;  /* esp_timer time of the first correct output */
    uint32_t timestamp;  /* of the last fresh output */
    bool have_timestamp;
    /* Since the start, logged at the stop (docs section 12.9). */
    uint32_t reads;
    uint32_t fresh;
    uint32_t without_flag;  /* aDA clear */
    uint32_t same_stamp;    /* aDA set, output counter unchanged */
    uint32_t outputs;       /* output counter advance over fresh reads */
    uint32_t same_in_row;
    uint32_t recoveries;    /* stop and start after stopped outputs */
    uint32_t stamp_back;    /* output counter went backwards */
    /* E5b.2 diagnosis of gyro-valid: fresh 6DOF outputs with aDA but no
     * gDA, and the first one: read index, time after settling, STATUSINT
     * (high byte) and STATUS0 (low byte). */
    bool gyro_started;      /* an output with gDA since the start */
    uint32_t gyro_held;     /* outputs held back for the gyroscope start */
    uint32_t without_gyro;
    uint32_t first_without_gyro_read;
    int64_t first_without_gyro_us;
    uint16_t first_without_gyro_status;
    /* gyro-rest diagnosis: published outputs whose gyro words are all
     * 0x8000 (qmi8658_gyro_fill), and the first one's read index, time
     * after settling and whole block. */
    uint32_t gyro_fill;
    uint32_t first_gyro_fill_read;
    int64_t first_gyro_fill_us;
    uint8_t first_gyro_fill_block[QMI8658_BLOCK_BYTES];
} qmi8658_t;

/* Board start: probes and resets; the configuration (power-down, sensors
 * off) follows QMI8658_RESET_US later, at the first start or stop, so the
 * boot does not wait. Not present (ESP_ERR_NOT_FOUND) when the chip does not
 * answer with its identity. */
esp_err_t qmi8658_attach(qmi8658_t *imu, i2c_master_bus_handle_t bus, uint32_t scl_hz, const qmi8658_axes_t *axes);
void qmi8658_detach(qmi8658_t *imu);
esp_err_t qmi8658_start(qmi8658_t *imu, bool gyro, uint32_t period_us);
/* Before qmi8658_settle_us() after the start: ESP_OK with an invalid reading
 * and no bus transfer. A reading is valid only with the data-available flag
 * and an output counter that moved since the last valid one. */
esp_err_t qmi8658_read(qmi8658_t *imu, roundie_motion_reading_t *out);
/* Disables both sensors and enters power-down (CTRL1 SensorDisable: typical
 * 6 uA against 15 uA with the sensors merely off, datasheet table 31). */
esp_err_t qmi8658_stop(qmi8658_t *imu);
#endif
