#pragma once
/* QMI8658 6-axis IMU on the shared I2C master (both boards, address 0x6B).
 * Register values follow the QMI8658A datasheet; each is an assumption until
 * the board check (WHO_AM_I, gravity magnitude and sign) confirms it,
 * docs/device-services.md section 12.9. */
#include <stdbool.h>
#include <stdint.h>
#include "roundie_motion.h"

#define QMI8658_ADDRESS 0x6B
#define QMI8658_ACCEL_RANGE_MG 8000U  /* +/- 8 g */
#define QMI8658_GYRO_RANGE_DPS 512U   /* +/- 512 degree per second */
#define QMI8658_PERIOD_MIN_US 20000U  /* 50 Hz: a read holds the 100 kHz bus 2.2 ms (1.85B) */
#define QMI8658_PERIOD_MAX_US 1000000U
/* Readings this soon after start are not used, nor the first new output
 * after it. Measured on the 1.85B (0.3.125p, 0.3.126): the first new
 * accelerometer output after a start had full-scale or fixed values (-2777 mg
 * on z), read 20-24 ms after the start and, after the first start since
 * boot, also later than 40 ms; the next was right. */
#define QMI8658_SETTLE_US 40000

/* Where each screen axis (x right, y up, z out of the screen) comes from:
 * the chip axis 0..2 and a sign. */
typedef struct {
    uint8_t source[3];
    int8_t sign[3];
} qmi8658_axes_t;

/* Pure: output data rate code (CTRL2/CTRL3 bits 3..0) for a sampling period,
 * at least two output samples per read. */
uint8_t qmi8658_rate_code(uint32_t period_us);
/* One read: STATUS0 to the last gyroscope byte (19 bytes); the axes start
 * at QMI8658_BLOCK_DATA (AX_L, 0x35). */
#define QMI8658_BLOCK_BYTES 19U
#define QMI8658_BLOCK_DATA 7U
/* Pure: the block to the screen frame (accel x, y, z, then gyro x, y, z,
 * little endian). Without the STATUS0 data-available flag the reading is not
 * new: invalid. An all-zero acceleration (no conversion yet) is invalid too. */
void qmi8658_convert(const uint8_t block[QMI8658_BLOCK_BYTES], bool gyro, const qmi8658_axes_t *axes,
                     roundie_motion_reading_t *out);

#ifdef ESP_PLATFORM
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    i2c_master_dev_handle_t device;
    qmi8658_axes_t axes;
    bool present;
    bool running;
    bool gyro;
    int64_t started_us; /* esp_timer time of the last start */
    bool settled;       /* the first new output since the start was dropped */
} qmi8658_t;

/* Board start: probes, resets and leaves the sensors disabled. Not present
 * (ESP_ERR_NOT_FOUND) when the chip does not answer with its identity. */
esp_err_t qmi8658_attach(qmi8658_t *imu, i2c_master_bus_handle_t bus, uint32_t scl_hz, const qmi8658_axes_t *axes);
void qmi8658_detach(qmi8658_t *imu);
esp_err_t qmi8658_start(qmi8658_t *imu, bool gyro, uint32_t period_us);
/* Before QMI8658_SETTLE_US after the start: ESP_OK with an invalid reading
 * and no bus transfer. The first new output after that is read and reported
 * invalid. */
esp_err_t qmi8658_read(qmi8658_t *imu, roundie_motion_reading_t *out);
/* Disables both sensors (the chip's lowest-power state short of a reset). */
esp_err_t qmi8658_stop(qmi8658_t *imu);
#endif
