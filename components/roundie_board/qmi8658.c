/* QMI8658 driver (qmi8658.h). Polling only: the interrupt lines are not used
 * (1.85B: R51 population unverified; 1.75C: the INT1 GPIO is disputed). */
#include <string.h>
#include "qmi8658.h"

#define REG_WHO_AM_I 0x00
#define REG_REVISION 0x01
#define REG_CTRL1 0x02
#define REG_CTRL2 0x03
#define REG_CTRL3 0x04
#define REG_CTRL7 0x08
#define REG_CTRL8 0x09
#define REG_CTRL9 0x0A
#define REG_CAL1_L 0x0B
#define REG_STATUSINT 0x2D /* then STATUS0, STATUS1, TIMESTAMP (3), TEMP (2), AX_L.. */
#define REG_GZ_H 0x40
#define REG_RESET_RESULT 0x4D
#define REG_RESET 0x60

#define WHO_AM_I_VALUE 0x05
#define CTRL1_ADDRESS_INCREMENT 0x40 /* little endian (BE bit clear) */
#define CTRL1_SENSOR_DISABLE 0x01    /* power-down: the 2 MHz oscillator off */
#define CTRL2_ACCEL_8G 0x20
#define CTRL3_GYRO_512DPS 0x50
#define CTRL7_ACCEL_ENABLE 0x01
#define CTRL7_GYRO_ENABLE 0x02
#define CTRL7_SYNC_SAMPLE 0x80 /* syncSmpl: reading STATUSINT locks the outputs until GZ_H */
#define CTRL8_HANDSHAKE_STATUSINT 0x80 /* CTRL9 done in STATUSINT bit 7, not INT1 */
#define CTRL9_NOP 0x00                  /* also the acknowledgement after CmdDone */
#define CTRL9_AHB_CLOCK_GATING 0x12
#define STATUSINT_CMD_DONE 0x80
#define STATUSINT_AVAILABLE 0x01
#define STATUSINT_LOCKED 0x02
#define RESET_DONE 0x80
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

uint32_t qmi8658_settle_us(bool gyro, uint8_t rate_code)
{
    /* Output rates in mHz for codes 5..8: accelerometer alone, and 6DOF
     * (datasheet table 26, CTRL2 and CTRL3). */
    static const uint32_t accel_mhz[] = {250000, 125000, 62500, 31250};
    static const uint32_t six_dof_mhz[] = {224200, 112100, 56050, 28025};
    uint32_t index = rate_code >= 0x05 && rate_code <= 0x08 ? (uint32_t)(rate_code - 0x05) : 3U;
    uint32_t odr_mhz = gyro ? six_dof_mhz[index] : accel_mhz[index];
    uint32_t three_outputs_us = (uint32_t)((3000000000ULL + odr_mhz - 1U) / odr_mhz);
    return (gyro ? 150000U : 3000U) + three_outputs_us;
}

bool qmi8658_hold_for_gyro(bool gyro_started, bool gyro_valid, int64_t since_settled_us)
{
    if (gyro_started || gyro_valid) {
        return false;
    }
    return since_settled_us < QMI8658_GYRO_START_LIMIT_US;
}

uint32_t qmi8658_timestamp(const uint8_t block[QMI8658_BLOCK_BYTES])
{
    return (uint32_t)block[3] | ((uint32_t)block[4] << 8) | ((uint32_t)block[5] << 16);
}

static int16_t word_at(const uint8_t *raw, uint32_t index)
{
    return (int16_t)(uint16_t)((uint16_t)raw[2U * index] | ((uint16_t)raw[2U * index + 1U] << 8));
}

bool qmi8658_gyro_fill(const uint8_t block[QMI8658_BLOCK_BYTES])
{
    const uint8_t *raw = block + QMI8658_BLOCK_DATA;
    for (uint32_t i = 3U; i < 6U; i++) {
        if (word_at(raw, i) != INT16_MIN) {
            return false;
        }
    }
    return true;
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
    /* With syncSmpl, STATUSINT Avail: a sample is available (and locked). */
    const bool available = (block[0] & STATUSINT_AVAILABLE) != 0;
    const uint8_t status = block[1];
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
    out->accel_valid = available && any && (status & STATUS0_ACCEL_NEW) != 0;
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
#include "esp_log.h"
#include <inttypes.h>

#define I2C_TIMEOUT_MS 50

static const char *TAG = "qmi8658";

#if CONFIG_ROUNDIE_DEV_ELF
#include <stdatomic.h>
/* E5b.1 development fault injection (roundie_board_motion_inject_nack): until
 * the deadline every transfer goes to an address no device answers, so the
 * bus sees a real address NACK through the same driver path. 0x6A is the
 * QMI8658 address with SA0 low; the chip answers at 0x6B only. */
#define NACK_ADDRESS (QMI8658_ADDRESS ^ 0x01)
static _Atomic int64_t nack_until_us;
static i2c_master_bus_handle_t nack_bus;
static uint32_t nack_scl_hz;
static i2c_master_dev_handle_t nack_device;
static bool nack_refused;

void roundie_board_motion_inject_nack(uint32_t duration_ms)
{
    atomic_store(&nack_until_us, esp_timer_get_time() + (int64_t)duration_ms * 1000);
    ESP_LOGW(TAG, "Development NACK injection for %" PRIu32 " ms", duration_ms);
}

/* Called only from the task that uses the sensor. */
static i2c_master_dev_handle_t device_for(qmi8658_t *imu)
{
    if (esp_timer_get_time() >= atomic_load(&nack_until_us) || nack_bus == NULL || nack_refused) {
        return imu->device;
    }
    if (nack_device == NULL) {
        if (i2c_master_probe(nack_bus, NACK_ADDRESS, I2C_TIMEOUT_MS) == ESP_OK) {
            ESP_LOGE(TAG, "0x%02x answers: NACK injection refused", NACK_ADDRESS);
            nack_refused = true;
            return imu->device;
        }
        const i2c_device_config_t config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = NACK_ADDRESS,
            .scl_speed_hz = nack_scl_hz,
        };
        if (i2c_master_bus_add_device(nack_bus, &config, &nack_device) != ESP_OK) {
            nack_refused = true;
            return imu->device;
        }
    }
    return nack_device;
}
#else
static i2c_master_dev_handle_t device_for(qmi8658_t *imu)
{
    return imu->device;
}
#endif

static esp_err_t write_register(qmi8658_t *imu, uint8_t reg, uint8_t value)
{
    const uint8_t bytes[2] = {reg, value};
    return i2c_master_transmit(device_for(imu), bytes, sizeof(bytes), I2C_TIMEOUT_MS);
}

static esp_err_t read_registers(qmi8658_t *imu, uint8_t reg, uint8_t *data, size_t length)
{
    return i2c_master_transmit_receive(device_for(imu), &reg, 1, data, length, I2C_TIMEOUT_MS);
}

/* CTRL9 protocol (datasheet section 5.9): the command, CmdDone in STATUSINT
 * (CTRL8 bit 7 selects it instead of INT1, which this driver does not use),
 * then NOP. Only with syncSmpl clear (section 6.1). */
static esp_err_t command(qmi8658_t *imu, uint8_t cal1_l, uint8_t value)
{
    esp_err_t error = write_register(imu, REG_CAL1_L, cal1_l);
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL9, value);
    }
    for (uint32_t poll = 0; error == ESP_OK && poll < 20U; poll++) {
        uint8_t status = 0;
        error = read_registers(imu, REG_STATUSINT, &status, 1);
        if (error == ESP_OK && (status & STATUSINT_CMD_DONE) != 0) {
            return write_register(imu, REG_CTRL9, CTRL9_NOP);
        }
        vTaskDelay(pdMS_TO_TICKS(1) > 0 ? pdMS_TO_TICKS(1) : 1);
    }
    return error == ESP_OK ? ESP_ERR_TIMEOUT : error;
}

/* Datasheet section 13.5: with syncSmpl cleared, wait 1 ms and read GZ_H,
 * which releases a lock a STATUSINT read may have left (also the CTRL9
 * handshake polls STATUSINT). */
static esp_err_t release_lock(qmi8658_t *imu)
{
    vTaskDelay(pdMS_TO_TICKS(1) > 0 ? pdMS_TO_TICKS(1) : 1);
    uint8_t ignored = 0;
    return read_registers(imu, REG_GZ_H, &ignored, 1);
}

#if CONFIG_ROUNDIE_QMI8658_RAW_TRACE
/* Diagnostic raw trace (Kconfig ROUNDIE_QMI8658_RAW_TRACE): one 6DOF start
 * at a time, used only from the task that uses the sensor. */
#define RAW_TRACE_READS 28U
typedef struct {
    int32_t since_start_us;
    int16_t error;
    uint8_t valid; /* bit 0 accel_valid, bit 1 gyro_valid after conversion */
    uint8_t block[QMI8658_BLOCK_BYTES];
} raw_trace_read_t;
static struct {
    bool active;
    uint32_t start;
    int64_t started_us;
    int64_t settled_us;
    int16_t ctrl_error;
    uint8_t ctrl[5]; /* CTRL1, CTRL2, CTRL3, CTRL7, CTRL8 read back */
    uint32_t count;
    raw_trace_read_t reads[RAW_TRACE_READS];
} raw_trace;
static uint32_t raw_trace_starts;

static void raw_trace_log(void)
{
    if (!raw_trace.active) {
        return;
    }
    raw_trace.active = false;
    ESP_LOGI(TAG, "QMI8658 raw start %" PRIu32 ": settle %" PRId64 " us, CTRL1-3,7,8 %02x %02x %02x %02x %02x (%d)",
             raw_trace.start, raw_trace.settled_us - raw_trace.started_us, raw_trace.ctrl[0], raw_trace.ctrl[1],
             raw_trace.ctrl[2], raw_trace.ctrl[3], raw_trace.ctrl[4], raw_trace.ctrl_error);
    for (uint32_t i = 0; i < raw_trace.count; i++) {
        const raw_trace_read_t *read = &raw_trace.reads[i];
        char hex[2U * QMI8658_BLOCK_BYTES + 1U];
        for (uint32_t j = 0; j < QMI8658_BLOCK_BYTES; j++) {
            static const char digits[] = "0123456789abcdef";
            hex[2U * j] = digits[read->block[j] >> 4];
            hex[2U * j + 1U] = digits[read->block[j] & 0x0FU];
        }
        hex[2U * QMI8658_BLOCK_BYTES] = '\0';
        ESP_LOGI(TAG, "QMI8658 raw %" PRIu32 ".%02" PRIu32 " t=%" PRId32 " e=%d v=%u %s", raw_trace.start, i,
                 read->since_start_us, read->error, (unsigned)read->valid, hex);
    }
}

static void raw_trace_begin(qmi8658_t *imu, int64_t started_us)
{
    raw_trace.active = true;
    raw_trace.start = ++raw_trace_starts;
    raw_trace.started_us = started_us;
    raw_trace.settled_us = imu->settled_us;
    raw_trace.count = 0;
    memset(raw_trace.ctrl, 0, sizeof(raw_trace.ctrl));
    static const uint8_t registers[5] = {REG_CTRL1, REG_CTRL2, REG_CTRL3, REG_CTRL7, REG_CTRL8};
    esp_err_t error = ESP_OK;
    for (uint32_t i = 0; i < 5U && error == ESP_OK; i++) {
        error = read_registers(imu, registers[i], &raw_trace.ctrl[i], 1);
    }
    raw_trace.ctrl_error = (int16_t)error;
}

static void raw_trace_read(esp_err_t error, const uint8_t block[QMI8658_BLOCK_BYTES],
                           const roundie_motion_reading_t *out)
{
    if (!raw_trace.active || raw_trace.count >= RAW_TRACE_READS) {
        return;
    }
    raw_trace_read_t *read = &raw_trace.reads[raw_trace.count++];
    read->since_start_us = (int32_t)(esp_timer_get_time() - raw_trace.started_us);
    read->error = (int16_t)error;
    read->valid = (uint8_t)((out->accel_valid ? 1U : 0U) | (out->gyro_valid ? 2U : 0U));
    if (block != NULL) {
        memcpy(read->block, block, QMI8658_BLOCK_BYTES);
    } else {
        memset(read->block, 0, QMI8658_BLOCK_BYTES);
    }
}
#else
static void raw_trace_log(void)
{
}
#endif

static void log_run(const qmi8658_t *imu, const char *why)
{
    raw_trace_log();
    if (imu->running) {
        ESP_LOGI(TAG, "QMI8658 run (%s): %" PRIu32 " reads, %" PRIu32 " fresh, %" PRIu32 " without aDA, %" PRIu32
                      " same stamp, %" PRIu32 " outputs over fresh reads, %" PRIu32 " recoveries, %" PRIu32
                      " stamp back",
                 why, imu->reads, imu->fresh, imu->without_flag, imu->same_stamp, imu->outputs, imu->recoveries,
                 imu->stamp_back);
        if (imu->gyro_held > 0) {
            ESP_LOGI(TAG, "QMI8658 run (%s): %" PRIu32 " outputs held for the gyroscope start", why, imu->gyro_held);
        }
        if (imu->without_gyro > 0) {
            ESP_LOGW(TAG, "QMI8658 run (%s): %" PRIu32 " fresh without gDA, first at read %" PRIu32 ", %" PRId64
                          " us after settling, STATUSINT 0x%02x STATUS0 0x%02x",
                     why, imu->without_gyro, imu->first_without_gyro_read, imu->first_without_gyro_us,
                     (unsigned)(imu->first_without_gyro_status >> 8), (unsigned)(imu->first_without_gyro_status & 0xFFU));
        }
        if (imu->gyro_fill > 0) {
            const uint8_t *b = imu->first_gyro_fill_block;
            ESP_LOGW(TAG, "QMI8658 run (%s): %" PRIu32 " outputs with gyro 0x8000, first at read %" PRIu32 ", %" PRId64
                          " us after settling, held %" PRIu32 ", block %02x %02x %02x %02x %02x %02x %02x %02x"
                          " %02x%02x %02x%02x %02x%02x %02x%02x %02x%02x %02x%02x",
                     why, imu->gyro_fill, imu->first_gyro_fill_read, imu->first_gyro_fill_us, imu->gyro_held, b[0],
                     b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[9], b[8], b[11], b[10], b[13], b[12], b[15], b[14],
                     b[17], b[16], b[19], b[18]);
        }
    }
}

/* Once after the reset: address increment, little endian, power-down. */
static esp_err_t configure(qmi8658_t *imu)
{
    if (imu->configured) {
        return ESP_OK;
    }
    int64_t ready_us = imu->reset_us + QMI8658_RESET_US;
    int64_t now_us = esp_timer_get_time();
    if (now_us < ready_us) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)((ready_us - now_us + 999) / 1000)) + 1);
    }
    /* 0x80 after a successful reset (datasheet section 7.4), until the
     * first sensor start or CTRL9 command overwrites it. */
    uint8_t reset_result = 0;
    esp_err_t error = read_registers(imu, REG_RESET_RESULT, &reset_result, 1);
    if (error == ESP_OK && reset_result != RESET_DONE) {
        ESP_LOGW(TAG, "QMI8658 reset result 0x%02x", reset_result);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL1, CTRL1_ADDRESS_INCREMENT | CTRL1_SENSOR_DISABLE);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL7, 0);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL8, CTRL8_HANDSHAKE_STATUSINT);
    }
    imu->configured = error == ESP_OK;
    imu->powered_down = imu->configured;
    return error;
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
#if CONFIG_ROUNDIE_DEV_ELF
    nack_bus = bus;
    nack_scl_hz = scl_hz;
#endif
    uint8_t identity = 0;
    error = read_registers(imu, REG_WHO_AM_I, &identity, 1);
    if (error == ESP_OK && identity != WHO_AM_I_VALUE) {
        error = ESP_ERR_NOT_FOUND;
    }
    uint8_t revision = 0;
    if (error == ESP_OK) {
        error = read_registers(imu, REG_REVISION, &revision, 1);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_RESET, RESET_VALUE);
        imu->reset_us = esp_timer_get_time();
    }
    if (error != ESP_OK) {
        qmi8658_detach(imu);
        return error;
    }
    imu->present = true;
    ESP_LOGI(TAG, "QMI8658 revision 0x%02x", revision);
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
    log_run(imu, "restart");
    esp_err_t error = configure(imu);
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL7, 0);
    }
    if (error == ESP_OK && imu->running) {
        error = release_lock(imu);
    }
    if (error == ESP_OK && imu->powered_down) {
        /* Out of power-down: the system turn-on time again (datasheet
         * tables 7-8); CTRL9 commands need the oscillator. */
        error = write_register(imu, REG_CTRL1, CTRL1_ADDRESS_INCREMENT);
        vTaskDelay(pdMS_TO_TICKS(QMI8658_RESET_US / 1000U) + 1);
        imu->powered_down = error != ESP_OK;
    }
    if (error == ESP_OK && !imu->gating_off) {
        /* With I2C the locking read needs the AHB clock gating off
         * (datasheet section 13.2.1). */
        error = command(imu, 0x01, CTRL9_AHB_CLOCK_GATING);
        imu->gating_off = error == ESP_OK;
        if (error == ESP_OK) {
            error = release_lock(imu);
        }
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL2, CTRL2_ACCEL_8G | code);
    }
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL3, CTRL3_GYRO_512DPS | code);
    }
    if (error == ESP_OK) {
        uint8_t sensors = gyro ? (CTRL7_ACCEL_ENABLE | CTRL7_GYRO_ENABLE) : CTRL7_ACCEL_ENABLE;
        error = write_register(imu, REG_CTRL7, CTRL7_SYNC_SAMPLE | sensors);
    }
    if (error == ESP_OK) {
        /* Seen on the 1.85B (docs/progress.md, QMI8658 raw trace): 6 of 60
         * starts after a 100-read run returned that run's last sample at the
         * first read (STATUSINT 0x03, STATUS0 0x01, stamp 250 instead of
         * 4..8); the release_lock() read happens with the sensors disabled.
         * The datasheet clears a lock left from a previous configuration by
         * reading GZ_H with the gyroscope enabled (section 11.5 step 4c,
         * 11.2.3), so one burst through GZ_H is done here, before the first
         * read. With it, 0 of 60 such starts returned a stale sample. The
         * Locked bit was not seen set at this read in that run; the log
         * below reports it if it is. */
        uint8_t flush[QMI8658_BLOCK_BYTES];
        error = read_registers(imu, REG_STATUSINT, flush, sizeof(flush));
        if (error == ESP_OK && (flush[0] & STATUSINT_LOCKED) != 0) {
            ESP_LOGI(TAG, "QMI8658 start: released a stale lock, STATUSINT 0x%02x STATUS0 0x%02x stamp %" PRIu32,
                     flush[0], flush[1], qmi8658_timestamp(flush));
        }
    }
    imu->running = error == ESP_OK;
    imu->gyro = gyro;
    imu->period_us = period_us;
    int64_t started_us = esp_timer_get_time();
    imu->settled_us = started_us + qmi8658_settle_us(gyro, code);
#if CONFIG_ROUNDIE_QMI8658_RAW_TRACE
    if (imu->running && gyro) {
        /* The readback (5 short transfers) ends well before settled_us. */
        raw_trace_begin(imu, started_us);
    }
#endif
    imu->have_timestamp = false;
    imu->reads = 0;
    imu->fresh = 0;
    imu->without_flag = 0;
    imu->same_stamp = 0;
    imu->same_in_row = 0;
    imu->recoveries = 0;
    imu->stamp_back = 0;
    imu->outputs = 0;
    imu->gyro_started = !gyro;
    imu->gyro_held = 0;
    imu->without_gyro = 0;
    imu->gyro_fill = 0;
    return error;
}

esp_err_t qmi8658_read(qmi8658_t *imu, roundie_motion_reading_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!imu->running) {
        return ESP_ERR_INVALID_STATE;
    }
    if (esp_timer_get_time() < imu->settled_us) {
        return ESP_OK;
    }
    /* One burst from STATUSINT: with syncSmpl, reading it while a sample is
     * available locks the outputs and reading GZ_H releases them (datasheet
     * section 13.2.3), so the axes come from one output. The lock takes at
     * most 48 us at these rates (tables 40-41); the data bytes follow
     * STATUSINT by 7 bytes on the bus, at least 140 us at 400 kHz. */
    uint8_t block[QMI8658_BLOCK_BYTES];
    esp_err_t error = read_registers(imu, REG_STATUSINT, block, sizeof(block));
    if (error != ESP_OK) {
#if CONFIG_ROUNDIE_QMI8658_RAW_TRACE
        raw_trace_read(error, NULL, out);
#endif
        return error;
    }
    imu->reads++;
    qmi8658_convert(block, imu->gyro, &imu->axes, out);
#if CONFIG_ROUNDIE_QMI8658_RAW_TRACE
    raw_trace_read(ESP_OK, block, out);
#endif
    if (!out->accel_valid) {
        imu->without_flag++;
        return ESP_OK;
    }
    if (!imu->gyro_started) {
        if (qmi8658_hold_for_gyro(false, out->gyro_valid, esp_timer_get_time() - imu->settled_us)) {
            imu->gyro_held++;
            memset(out, 0, sizeof(*out));
            return ESP_OK;
        }
        imu->gyro_started = true;
    }
    uint32_t stamp = qmi8658_timestamp(block);
    if (imu->have_timestamp && stamp == imu->timestamp) {
        imu->same_stamp++;
        imu->same_in_row++;
        memset(out, 0, sizeof(*out));
        /* The rate gives at least two outputs per read (qmi8658_rate_code),
         * so a repeated stamp means the outputs stopped. Seen on the 1.85B:
         * the first start after the chip's reset stays locked (STATUSINT
         * 0x03, the stamp frozen) although every read ends at GZ_H. The
         * section 13.5 sequence did not restart it; a stop and a start did
         * (docs section 12.9). */
        if (imu->same_in_row >= 2U) {
            ESP_LOGW(TAG, "QMI8658 outputs stopped: STATUSINT 0x%02x STATUS0 0x%02x", block[0], block[1]);
            uint32_t recoveries = imu->recoveries + 1U;
            error = qmi8658_stop(imu);
            if (error == ESP_OK) {
                error = qmi8658_start(imu, imu->gyro, imu->period_us);
            }
            imu->recoveries = recoveries;
        }
        return error;
    }
    imu->same_in_row = 0;
    if (imu->have_timestamp) {
        uint32_t advance = (stamp - imu->timestamp) & 0xFFFFFFU;
        if (advance > 0x800000U) {
            imu->stamp_back++;
        } else {
            imu->outputs += advance;
        }
    }
    imu->timestamp = stamp;
    imu->have_timestamp = true;
    imu->fresh++;
    if (imu->gyro && !out->gyro_valid) {
        if (imu->without_gyro == 0) {
            imu->first_without_gyro_read = imu->reads;
            imu->first_without_gyro_us = esp_timer_get_time() - imu->settled_us;
            imu->first_without_gyro_status = (uint16_t)(((uint16_t)block[0] << 8) | block[1]);
        }
        imu->without_gyro++;
    }
    if (out->gyro_valid && qmi8658_gyro_fill(block)) {
        if (imu->gyro_fill == 0) {
            imu->first_gyro_fill_read = imu->reads;
            imu->first_gyro_fill_us = esp_timer_get_time() - imu->settled_us;
            memcpy(imu->first_gyro_fill_block, block, QMI8658_BLOCK_BYTES);
        }
        imu->gyro_fill++;
    }
    return ESP_OK;
}

/* The first start after the chip's reset gave one wrong output and then
 * none (docs section 12.9), so the first stop runs the accelerometer once:
 * start, settle, one read, stop. */
static esp_err_t prime(qmi8658_t *imu)
{
    imu->primed = true;
    esp_err_t error = qmi8658_start(imu, false, 1);
    if (error == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(qmi8658_settle_us(false, qmi8658_rate_code(1)) / 1000U + 5U) + 1);
        roundie_motion_reading_t reading;
        error = qmi8658_read(imu, &reading);
        ESP_LOGI(TAG, "QMI8658 prime: %s, z %d mg", esp_err_to_name(error), reading.accel_mg[2]);
    }
    return error;
}

esp_err_t qmi8658_stop(qmi8658_t *imu)
{
    if (!imu->present) {
        return ESP_OK;
    }
    if (!imu->primed) {
        esp_err_t error = prime(imu);
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 prime: %s", esp_err_to_name(error));
        }
    }
    log_run(imu, "stop");
    imu->running = false;
    esp_err_t error = configure(imu);
    if (error == ESP_OK) {
        error = write_register(imu, REG_CTRL7, 0);
    }
    if (error == ESP_OK && imu->gating_off) {
        error = command(imu, 0x00, CTRL9_AHB_CLOCK_GATING);
        imu->gating_off = error != ESP_OK;
    }
    if (error == ESP_OK && !imu->powered_down) {
        error = write_register(imu, REG_CTRL1, CTRL1_ADDRESS_INCREMENT | CTRL1_SENSOR_DISABLE);
        imu->powered_down = error == ESP_OK;
    }
    return error;
}
#endif
