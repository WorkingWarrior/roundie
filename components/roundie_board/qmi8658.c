/* QMI8658 driver (qmi8658.h). Polling only: the interrupt lines are not used
 * (1.85B: R51 population unverified; 1.75C: the INT1 GPIO is disputed). */
#include <string.h>
#include "qmi8658.h"

#define REG_WHO_AM_I 0x00
#define REG_CTRL1 0x02
#define REG_CTRL2 0x03
#define REG_CTRL3 0x04
#define REG_CTRL7 0x08
#define REG_STATUS0 0x2E /* then STATUS1, TIMESTAMP (3), TEMP (2), AX_L.. */
#define REG_RESET 0x60

#define WHO_AM_I_VALUE 0x05
#define CTRL1_ADDRESS_INCREMENT 0x40 /* little endian (BE bit clear) */
#define CTRL2_ACCEL_8G 0x20
#define CTRL3_GYRO_512DPS 0x50
#define CTRL7_ACCEL_ENABLE 0x01
#define CTRL7_GYRO_ENABLE 0x02
#define STATUS0_ACCEL_NEW 0x01 /* aDA */
#define STATUS0_GYRO_NEW 0x02  /* gDA */
#define RESET_VALUE 0xB0

uint8_t qmi8658_rate_code(uint32_t period_us)
{
    /* Codes 8..5: accelerometer 31.25, 62.5, 125, 250 Hz (gyroscope 28, 56,
     * 112, 224 Hz). */
    static const struct {
        uint8_t code;
        uint32_t hz;
    } rates[] = {{0x08, 28}, {0x07, 56}, {0x06, 112}, {0x05, 224}};
    for (uint32_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        if ((uint64_t)rates[i].hz * period_us >= 2000000ULL) {
            return rates[i].code;
        }
    }
    return rates[sizeof(rates) / sizeof(rates[0]) - 1].code;
}

static int16_t word_at(const uint8_t *raw, uint32_t index)
{
    return (int16_t)(uint16_t)((uint16_t)raw[2U * index] | ((uint16_t)raw[2U * index + 1U] << 8));
}

static int16_t saturate(int32_t value)
{
    if (value > INT16_MAX) {
        return INT16_MAX;
    }
    if (value < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)value;
}

void qmi8658_convert(const uint8_t block[QMI8658_BLOCK_BYTES], bool gyro, const qmi8658_axes_t *axes,
                     roundie_motion_reading_t *out)
{
    memset(out, 0, sizeof(*out));
    const uint8_t status = block[0];
    const uint8_t *raw = block + QMI8658_BLOCK_DATA;
    int32_t accel[3];
    int32_t rate[3];
    bool any = false;
    for (uint32_t i = 0; i < 3U; i++) {
        /* +/- 8 g: 4096 LSB per g; +/- 512 dps: 64 LSB per dps. */
        int16_t a = word_at(raw, i);
        int16_t g = word_at(raw, 3U + i);
        any = any || a != 0;
        accel[i] = ((int32_t)a * 1000) / 4096;
        rate[i] = ((int32_t)g * 10) / 64;
    }
    out->accel_valid = any && (status & STATUS0_ACCEL_NEW) != 0;
    out->gyro_valid = gyro && out->accel_valid && (status & STATUS0_GYRO_NEW) != 0;
    for (uint32_t i = 0; i < 3U; i++) {
        uint8_t source = axes->source[i];
        int32_t sign = axes->sign[i] < 0 ? -1 : 1;
        if (out->accel_valid) {
            out->accel_mg[i] = saturate(sign * accel[source]);
        }
        if (out->gyro_valid) {
            out->gyro_ddps[i] = saturate(sign * rate[source]);
        }
    }
}

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

#define I2C_TIMEOUT_MS 50

static esp_err_t write_register(qmi8658_t *imu, uint8_t reg, uint8_t value)
{
    const uint8_t bytes[2] = {reg, value};
    return i2c_master_transmit(imu->device, bytes, sizeof(bytes), I2C_TIMEOUT_MS);
}

static esp_err_t read_registers(qmi8658_t *imu, uint8_t reg, uint8_t *data, size_t length)
{
    return i2c_master_transmit_receive(imu->device, &reg, 1, data, length, I2C_TIMEOUT_MS);
}

esp_err_t qmi8658_attach(qmi8658_t *imu, i2c_master_bus_handle_t bus, uint32_t scl_hz, const qmi8658_axes_t *axes)
{
    memset(imu, 0, sizeof(*imu));
    imu->axes = *axes;
    esp_err_t error = i2c_master_probe(bus, QMI8658_ADDRESS, I2C_TIMEOUT_MS);
    if (error != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = QMI8658_ADDRESS,
        .scl_speed_hz = scl_hz,
    };
    error = i2c_master_bus_add_device(bus, &config, &imu->device);
    if (error != ESP_OK) {
        return error;
    }
    uint8_t identity = 0;
    error = read_registers(imu, REG_WHO_AM_I, &identity, 1);
    if (error == ESP_OK && identity != WHO_AM_I_VALUE) {
        error = ESP_ERR_NOT_FOUND;
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_RESET, RESET_VALUE);
    }
    if (error == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
        error = write_register(imu, REG_CTRL1, CTRL1_ADDRESS_INCREMENT);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL7, 0);
    }
    if (error != ESP_OK) {
        qmi8658_detach(imu);
        return error;
    }
    imu->present = true;
    return ESP_OK;
}

void qmi8658_detach(qmi8658_t *imu)
{
    if (imu->device != NULL) {
        (void)i2c_master_bus_rm_device(imu->device);
    }
    imu->device = NULL;
    imu->present = false;
    imu->running = false;
}

esp_err_t qmi8658_start(qmi8658_t *imu, bool gyro, uint32_t period_us)
{
    if (!imu->present) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint8_t code = qmi8658_rate_code(period_us);
    esp_err_t error = write_register(imu, REG_CTRL7, 0);
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL2, CTRL2_ACCEL_8G | code);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL3, CTRL3_GYRO_512DPS | code);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL7, gyro ? (CTRL7_ACCEL_ENABLE | CTRL7_GYRO_ENABLE) : CTRL7_ACCEL_ENABLE);
    }
    imu->running = error == ESP_OK;
    imu->gyro = gyro;
    imu->started_us = esp_timer_get_time();
    imu->settled = false;
    return error;
}

esp_err_t qmi8658_read(qmi8658_t *imu, roundie_motion_reading_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!imu->running) {
        return ESP_ERR_INVALID_STATE;
    }
    if (esp_timer_get_time() - imu->started_us < QMI8658_SETTLE_US) {
        return ESP_OK;
    }
    uint8_t block[QMI8658_BLOCK_BYTES];
    esp_err_t error = read_registers(imu, REG_STATUS0, block, sizeof(block));
    if (error != ESP_OK) {
        return error;
    }
    qmi8658_convert(block, imu->gyro, &imu->axes, out);
    if (!imu->settled && out->accel_valid) {
        imu->settled = true;
        memset(out, 0, sizeof(*out));
    }
    return ESP_OK;
}

esp_err_t qmi8658_stop(qmi8658_t *imu)
{
    if (!imu->present) {
        return ESP_OK;
    }
    imu->running = false;
    return write_register(imu, REG_CTRL7, 0);
}
#endif
