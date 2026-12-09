/* ABI 4 motion service state (components/roundie_elf/motion4_state.c) and the
 * QMI8658 pure conversion (components/roundie_board/qmi8658.c): admission,
 * clamping, demand, pause and gap, sample masking and the screen-frame axis
 * maps of both boards. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_board/qmi8658.h"
#include "../components/roundie_elf/motion4_state.h"

#define ACCEL REP_MOTION_SENSOR_ACCEL
#define GYRO REP_MOTION_SENSOR_GYRO

static void configure(rep4_motion_t *motion, uint32_t sensors)
{
    roundie_elf_motion_config_t config;
    memset(&config, 0, sizeof(config));
    config.sensors = sensors;
    config.period_min_us = 20000;
    config.period_max_us = 1000000;
    config.accel_range_mg = 8000;
    config.gyro_range_dps = 512;
    rep4_motion_configure(motion, &config);
}

static roundie_elf_motion_sample_t reading(int64_t when)
{
    roundie_elf_motion_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.accel_valid = true;
    sample.gyro_valid = true;
    sample.accel_mg[0] = 10;
    sample.accel_mg[1] = -20;
    sample.accel_mg[2] = 1000;
    sample.gyro_ddps[0] = 5;
    sample.gyro_ddps[1] = -6;
    sample.gyro_ddps[2] = 7;
    sample.sampled_us = when;
    return sample;
}

static void test_configure(void)
{
    rep4_motion_t motion;
    configure(&motion, ACCEL | GYRO | 0x80);
    assert(motion.info.struct_size == sizeof(rep_motion_info_t));
    assert(motion.info.sensors == (ACCEL | GYRO));
    assert(motion.info.gyro_range_dps == 512);
    configure(&motion, ACCEL);
    assert(motion.info.sensors == ACCEL && motion.info.gyro_range_dps == 0);
}

static void test_admit(void)
{
    rep4_motion_t motion;
    uint32_t granted = 1;
    configure(&motion, ACCEL);
    assert(rep4_motion_admit(&motion, 0, 100000, false, &granted) == REP_ERR_INVALID && granted == 0);
    assert(rep4_motion_admit(&motion, 0x4, 100000, false, &granted) == REP_ERR_INVALID);
    assert(rep4_motion_admit(&motion, ACCEL, 0, false, &granted) == REP_ERR_INVALID);
    assert(rep4_motion_admit(&motion, GYRO, 100000, false, &granted) == REP_ERR_UNSUPPORTED);
    assert(rep4_motion_admit(&motion, ACCEL | GYRO, 100000, false, &granted) == REP_ERR_UNSUPPORTED);
    /* Clamping to [min, max]. */
    assert(rep4_motion_admit(&motion, ACCEL, 1, false, &granted) == REP_OK && granted == 20000);
    assert(rep4_motion_admit(&motion, ACCEL, 20000, false, &granted) == REP_OK && granted == 20000);
    assert(rep4_motion_admit(&motion, ACCEL, 123456, false, &granted) == REP_OK && granted == 123456);
    assert(rep4_motion_admit(&motion, ACCEL, 1000000, false, &granted) == REP_OK && granted == 1000000);
    assert(rep4_motion_admit(&motion, ACCEL, UINT32_MAX, false, &granted) == REP_OK && granted == 1000000);
    /* One subscription: BUSY while open, reclaimed once closed. */
    rep4_motion_hold(&motion, 3, 0x101, ACCEL, 20000);
    assert(rep4_motion_admit(&motion, ACCEL, 100000, true, &granted) == REP_ERR_BUSY && granted == 0);
    assert(motion.held);
    assert(rep4_motion_admit(&motion, ACCEL, 100000, false, &granted) == REP_OK && granted == 100000);
    assert(!motion.held && motion.handle == 0);
}

static void test_demand_pause(void)
{
    rep4_motion_t motion;
    uint32_t period = 1;
    configure(&motion, ACCEL | GYRO);
    assert(rep4_motion_demand(&motion, false, &period) == 0 && period == 0);
    rep4_motion_hold(&motion, 3, 0x101, ACCEL | GYRO, 50000);
    assert(rep4_motion_demand(&motion, true, &period) == (ACCEL | GYRO) && period == 50000);
    rep4_motion_pause(&motion, true);
    assert(rep4_motion_demand(&motion, true, &period) == 0 && period == 0);
    roundie_elf_motion_sample_t sample = reading(100);
    rep_event_v4_t event;
    assert(!rep4_motion_sample(&motion, &sample, &event));
    rep4_motion_pause(&motion, false);
    assert(rep4_motion_demand(&motion, true, &period) == (ACCEL | GYRO) && period == 50000);
    /* The first sample after the pause carries GAP, the next one not. */
    assert(rep4_motion_sample(&motion, &sample, &event));
    assert((event.flags & REP_EVENT_F_GAP) != 0);
    assert(rep4_motion_sample(&motion, &sample, &event));
    assert((event.flags & REP_EVENT_F_GAP) == 0);
    /* Resume without a pause sets no gap. */
    rep4_motion_pause(&motion, false);
    assert(rep4_motion_sample(&motion, &sample, &event) && (event.flags & REP_EVENT_F_GAP) == 0);
    /* Closed handle: demand releases the subscription. */
    assert(rep4_motion_demand(&motion, false, &period) == 0 && period == 0);
    assert(!motion.held && !motion.latest_valid);
    /* Pause without a subscription does nothing. */
    rep4_motion_pause(&motion, true);
    assert(!motion.paused);
}

static void test_sample(void)
{
    rep4_motion_t motion;
    rep_event_v4_t event;
    configure(&motion, ACCEL | GYRO);
    roundie_elf_motion_sample_t sample = reading(INT64_C(5000000));
    assert(!rep4_motion_sample(&motion, &sample, &event));
    rep4_motion_hold(&motion, 3, 0x101, ACCEL, 20000);
    assert(rep4_motion_sample(&motion, &sample, &event));
    assert(event.service == REP_SVC_MOTION && event.kind == REP_MOTION_EVENT_SAMPLE);
    assert(event.revision == 1 && event.monotonic_us == 5000000U);
    assert(event.payload_length == sizeof(rep_motion_sample_event_t));
    rep_motion_sample_event_t payload;
    memcpy(&payload, event.data, sizeof(payload));
    /* Only the granted sensor. */
    assert(payload.flags == REP_MOTION_ACCEL_VALID && payload.period_us == 20000);
    assert(payload.accel_mg[0] == 10 && payload.accel_mg[1] == -20 && payload.accel_mg[2] == 1000);
    assert(payload.gyro_ddps[0] == 0 && payload.gyro_ddps[1] == 0 && payload.gyro_ddps[2] == 0);
    assert(motion.latest_valid && motion.latest.sequence == 1 && motion.latest.sampled_us == 5000000U);
    assert(motion.latest.struct_size == sizeof(rep_motion_sample_t));
    /* An invalid acceleration yields no sample and keeps the sequence. */
    sample.accel_valid = false;
    assert(!rep4_motion_sample(&motion, &sample, &event));
    assert(motion.sequence == 1);
    /* Both sensors. */
    rep4_motion_release(&motion);
    rep4_motion_hold(&motion, 3, 0x102, ACCEL | GYRO, 40000);
    sample = reading(6000000);
    assert(rep4_motion_sample(&motion, &sample, &event) && event.revision == 2);
    memcpy(&payload, event.data, sizeof(payload));
    assert(payload.flags == (REP_MOTION_ACCEL_VALID | REP_MOTION_GYRO_VALID));
    assert(payload.gyro_ddps[0] == 5 && payload.gyro_ddps[1] == -6 && payload.gyro_ddps[2] == 7);
    /* A gyroscope-only reading still counts when the gyroscope is granted. */
    sample.accel_valid = false;
    assert(rep4_motion_sample(&motion, &sample, &event));
    memcpy(&payload, event.data, sizeof(payload));
    assert(payload.flags == REP_MOTION_GYRO_VALID && payload.accel_mg[2] == 0);
    /* Gyroscope only: the acceleration of the reading is not passed on. */
    rep4_motion_release(&motion);
    rep4_motion_hold(&motion, 3, 0x103, GYRO, 40000);
    sample = reading(7000000);
    assert(rep4_motion_sample(&motion, &sample, &event));
    memcpy(&payload, event.data, sizeof(payload));
    assert(payload.flags == REP_MOTION_GYRO_VALID);
    assert(payload.accel_mg[0] == 0 && payload.accel_mg[1] == 0 && payload.accel_mg[2] == 0);
    assert(motion.latest.flags == REP_MOTION_GYRO_VALID && motion.latest.accel_mg[2] == 0);
    /* A negative time is not reported as a huge one. */
    sample = reading(-1);
    assert(rep4_motion_sample(&motion, &sample, &event) && event.monotonic_us == 0);
}

static void put(uint8_t block[QMI8658_BLOCK_BYTES], uint32_t index, int16_t value)
{
    block[QMI8658_BLOCK_DATA + 2U * index] = (uint8_t)((uint16_t)value & 0xFFU);
    block[QMI8658_BLOCK_DATA + 2U * index + 1U] = (uint8_t)((uint16_t)value >> 8);
}

static void test_convert(void)
{
    const qmi8658_axes_t identity = {{0, 1, 2}, {1, 1, 1}};
    const qmi8658_axes_t rotated = {{1, 0, 2}, {-1, 1, 1}}; /* 1.75C */
    uint8_t raw[QMI8658_BLOCK_BYTES];
    roundie_motion_reading_t out;
    memset(raw, 0, sizeof(raw));
    raw[0] = 0x01; /* STATUSINT Avail */
    raw[1] = 0x03; /* STATUS0 aDA, gDA */
    qmi8658_convert(raw, true, &identity, &out);
    assert(!out.accel_valid && !out.gyro_valid);
    put(raw, 0, 1024);   /* 250 mg */
    put(raw, 1, -2048);  /* -500 mg */
    put(raw, 2, 4096);   /* 1000 mg */
    put(raw, 3, 64);     /* 1 dps */
    put(raw, 4, -640);   /* -10 dps */
    put(raw, 5, 6400);   /* 100 dps */
    qmi8658_convert(raw, false, &identity, &out);
    assert(out.accel_valid && !out.gyro_valid);
    assert(out.accel_mg[0] == 250 && out.accel_mg[1] == -500 && out.accel_mg[2] == 1000);
    assert(out.gyro_ddps[0] == 0 && out.gyro_ddps[1] == 0 && out.gyro_ddps[2] == 0);
    qmi8658_convert(raw, true, &identity, &out);
    assert(out.gyro_valid);
    assert(out.gyro_ddps[0] == 10 && out.gyro_ddps[1] == -100 && out.gyro_ddps[2] == 1000);
    /* Not new (STATUS0 without aDA): invalid; without gDA: no rotation. */
    raw[1] = 0x02;
    qmi8658_convert(raw, true, &identity, &out);
    assert(!out.accel_valid && !out.gyro_valid && out.accel_mg[2] == 0);
    raw[1] = 0x01;
    qmi8658_convert(raw, true, &identity, &out);
    assert(out.accel_valid && !out.gyro_valid && out.gyro_ddps[2] == 0);
    raw[1] = 0x03;
    /* No sample available (not locked): invalid even with aDA. */
    raw[0] = 0x00;
    qmi8658_convert(raw, true, &identity, &out);
    assert(!out.accel_valid && !out.gyro_valid);
    raw[0] = 0x01;
    /* Other status and header bytes are ignored. */
    for (uint32_t i = 2; i < QMI8658_BLOCK_DATA; i++) {
        raw[i] = 0xFF;
    }
    raw[0] = 0x83;
    raw[1] = 0xF3;
    qmi8658_convert(raw, true, &identity, &out);
    assert(out.accel_valid && out.gyro_valid && out.accel_mg[0] == 250);
    raw[0] = 0x01;
    raw[1] = 0x03;
    /* Screen x = -chip y, screen y = chip x. */
    qmi8658_convert(raw, true, &rotated, &out);
    assert(out.accel_mg[0] == 500 && out.accel_mg[1] == 250 && out.accel_mg[2] == 1000);
    assert(out.gyro_ddps[0] == 100 && out.gyro_ddps[1] == 10 && out.gyro_ddps[2] == 1000);
    /* Full scale, negated, stays in range. */
    put(raw, 1, INT16_MIN);
    put(raw, 4, INT16_MIN);
    qmi8658_convert(raw, true, &rotated, &out);
    assert(out.accel_mg[0] == 8000 && out.gyro_ddps[0] == 5120);
}

static void test_settle_and_timestamp(void)
{
    /* Accelerometer alone: 3 ms + 3/ODR (250, 125, 62.5, 31.25 Hz). */
    assert(qmi8658_settle_us(false, 0x05) == 3000U + 12000U);
    assert(qmi8658_settle_us(false, 0x06) == 3000U + 24000U);
    assert(qmi8658_settle_us(false, 0x07) == 3000U + 48000U);
    assert(qmi8658_settle_us(false, 0x08) == 3000U + 96000U);
    /* With the gyroscope: 150 ms + 3/ODR at the gyroscope rates (224.2,
     * 112.1, 56.05, 28.025 Hz), rounded up. */
    assert(qmi8658_settle_us(true, 0x05) == 150000U + 13381U);
    assert(qmi8658_settle_us(true, 0x06) == 150000U + 26762U);
    assert(qmi8658_settle_us(true, 0x07) == 150000U + 53524U);
    assert(qmi8658_settle_us(true, 0x08) == 150000U + 107048U);
    /* An unknown code takes the slowest rate. */
    assert(qmi8658_settle_us(true, 0x02) == qmi8658_settle_us(true, 0x08));
    uint8_t raw[QMI8658_BLOCK_BYTES];
    memset(raw, 0, sizeof(raw));
    raw[3] = 0x56;
    raw[4] = 0x34;
    raw[5] = 0x12;
    raw[6] = 0xFF;
    assert(qmi8658_timestamp(raw) == 0x123456U);
}

static void test_rate_code(void)
{
    /* At least two output samples per read. */
    assert(qmi8658_rate_code(1000000) == 0x08);
    assert(qmi8658_rate_code(100000) == 0x08);
    assert(qmi8658_rate_code(71429) == 0x08);
    assert(qmi8658_rate_code(71428) == 0x07);
    assert(qmi8658_rate_code(35715) == 0x07);
    assert(qmi8658_rate_code(35714) == 0x06);
    assert(qmi8658_rate_code(20000) == 0x06);
    assert(qmi8658_rate_code(17858) == 0x06);
    assert(qmi8658_rate_code(17857) == 0x05);
    assert(qmi8658_rate_code(1) == 0x05);
}

int main(void)
{
    test_configure();
    test_admit();
    test_demand_pause();
    test_sample();
    test_convert();
    test_rate_code();
    test_settle_and_timestamp();
    printf("test_rep4_motion: PASS\n");
    return 0;
}
