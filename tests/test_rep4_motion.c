/* ABI 4 motion service state (components/roundie_elf/motion4_state.c) and the
 * QMI8658 pure conversion (components/roundie_board/qmi8658.c): admission,
 * clamping, demand, pause and gap, sample masking and the screen-frame axis
 * maps of both boards. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_board/qmi8658.h"
#include "../components/roundie_elf/motion4_state.h"
#include "roundie_motion_sampler.h"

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

static void test_gyro_fill(void)
{
    uint8_t raw[QMI8658_BLOCK_BYTES];
    memset(raw, 0, sizeof(raw));
    assert(!qmi8658_gyro_fill(raw));
    put(raw, 3, INT16_MIN);
    put(raw, 4, INT16_MIN);
    assert(!qmi8658_gyro_fill(raw));
    put(raw, 5, INT16_MIN);
    assert(qmi8658_gyro_fill(raw));
    /* The accelerometer words do not matter; one other gyro word does. */
    put(raw, 0, INT16_MIN);
    put(raw, 2, 4096);
    assert(qmi8658_gyro_fill(raw));
    put(raw, 4, INT16_MIN + 1);
    assert(!qmi8658_gyro_fill(raw));
    put(raw, 4, INT16_MIN);
    put(raw, 3, INT16_MAX);
    assert(!qmi8658_gyro_fill(raw));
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

static void test_hold_for_gyro(void)
{
    /* E5b.2 gyro-valid: outputs without gDA after a 6DOF start are held
     * until the first gDA, at most the limit after settling. */
    assert(qmi8658_hold_for_gyro(false, false, 0));
    assert(qmi8658_hold_for_gyro(false, false, 45018));
    assert(qmi8658_hold_for_gyro(false, false, QMI8658_GYRO_START_LIMIT_US - 1));
    /* A gyroscope that never starts is reported, not hidden. */
    assert(!qmi8658_hold_for_gyro(false, false, QMI8658_GYRO_START_LIMIT_US));
    /* The first gDA ends the hold; later outputs without gDA are reported. */
    assert(!qmi8658_hold_for_gyro(false, true, 0));
    assert(!qmi8658_hold_for_gyro(true, false, 0));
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

/* E5b.2: the sampler task's decisions (roundie_motion_sampler.h), driven by
 * a model of the task loop in main/main.c with a scripted sensor. */
typedef struct {
    roundie_motion_sampler_t state;
    uint32_t demand;          /* sensors the service asks for */
    uint32_t demand_period_us;
    bool start_ok;            /* scripted outcome of the next starts */
    bool stop_ok;
    roundie_motion_read_t read_result;
    uint32_t starts;
    uint32_t stops;
    uint32_t reads;
    uint32_t last_start_sensors;
    uint32_t last_wait_ms;    /* the wait of the last pass, 0: the period */
    bool idle_wait;           /* the last pass waits for a demand change only */
} sampler_model_t;

static void model_init(sampler_model_t *model)
{
    memset(model, 0, sizeof(*model));
    roundie_motion_sampler_init(&model->state);
    model->start_ok = true;
    model->stop_ok = true;
    model->read_result = ROUNDIE_MOTION_READ_OK;
}

/* One pass of the loop, up to its wait. */
static void model_pass(sampler_model_t *model)
{
    model->last_wait_ms = 0;
    model->idle_wait = false;
    if (roundie_motion_sampler_differs(&model->state, model->demand, model->demand_period_us)) {
        bool ok = true;
        if (model->demand == 0) {
            model->stops++;
            ok = model->stop_ok;
        } else {
            model->starts++;
            model->last_start_sensors = model->demand;
            ok = model->start_ok;
        }
        uint32_t wait_ms = roundie_motion_sampler_applied(&model->state, model->demand, model->demand_period_us, ok);
        if (wait_ms > 0) {
            model->last_wait_ms = wait_ms;
            return;
        }
    }
    if (!model->state.running) {
        model->idle_wait = true;
        return;
    }
    model->reads++;
    model->last_wait_ms = roundie_motion_sampler_read_done(&model->state, model->read_result);
}

static void test_sampler_start_retry(void)
{
    sampler_model_t model;
    model_init(&model);
    model_pass(&model);
    assert(model.idle_wait && model.starts == 0 && model.stops == 0); /* no demand: no I2C */
    model.demand = ACCEL;
    model.demand_period_us = 20000;
    model.start_ok = false;
    const uint32_t expected[] = {100, 200, 400, 800, 1000, 1000};
    for (uint32_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        model_pass(&model);
        assert(model.starts == i + 1U && model.last_wait_ms == expected[i] && model.reads == 0);
    }
    model.start_ok = true;
    model_pass(&model);
    assert(model.starts == 7 && model.reads == 1 && model.last_wait_ms == 0 && model.state.retry_ms == 0);
    model_pass(&model);
    assert(model.starts == 7 && model.reads == 2); /* served: no further start */
}

static void test_sampler_stop_retry(void)
{
    sampler_model_t model;
    model_init(&model);
    model.demand = ACCEL | GYRO;
    model.demand_period_us = 100000;
    model_pass(&model);
    assert(model.starts == 1 && model.reads == 1);
    model.demand = 0;
    model.stop_ok = false;
    model_pass(&model);
    assert(model.stops == 1 && model.last_wait_ms == 100 && !model.state.running);
    /* A failed stop is not served: the sensor would stay powered. */
    model_pass(&model);
    assert(model.stops == 2 && model.last_wait_ms == 200 && model.reads == 1);
    model.stop_ok = true;
    model_pass(&model);
    assert(model.stops == 3 && model.idle_wait && model.state.retry_ms == 0);
    model_pass(&model);
    assert(model.stops == 3 && model.idle_wait);
}

static void test_sampler_driver_stopped(void)
{
    sampler_model_t model;
    model_init(&model);
    model.demand = ACCEL;
    model.demand_period_us = 20000;
    model_pass(&model);
    assert(model.starts == 1 && model.reads == 1);
    /* A transfer failure: the sensor keeps running, reads back off. */
    model.read_result = ROUNDIE_MOTION_READ_FAILED;
    model_pass(&model);
    assert(model.last_wait_ms == 100 && model.state.read_failed && model.state.running);
    model_pass(&model);
    assert(model.last_wait_ms == 200 && model.starts == 1 && model.reads == 3);
    /* The driver's own restart failed: the same demand is started again
     * (before E5b.2 every later read failed until the demand changed). */
    model.read_result = ROUNDIE_MOTION_READ_NOT_RUNNING;
    model_pass(&model);
    assert(model.last_wait_ms == 400 && !model.state.running && model.reads == 4);
    model.read_result = ROUNDIE_MOTION_READ_OK;
    model.start_ok = false;
    model_pass(&model);
    assert(model.starts == 2 && model.last_wait_ms == 800 && model.reads == 4);
    model.start_ok = true;
    model_pass(&model);
    assert(model.starts == 3 && model.reads == 5 && model.last_wait_ms == 0 && !model.state.read_failed);
}

static void test_sampler_demand_during_backoff(void)
{
    sampler_model_t model;
    model_init(&model);
    model.demand = ACCEL;
    model.demand_period_us = 20000;
    model.start_ok = false;
    model_pass(&model);
    assert(model.starts == 1 && model.last_wait_ms == 100);
    /* The subscription closes during the backoff: stop, no start. */
    model.demand = 0;
    model_pass(&model);
    assert(model.starts == 1 && model.stops == 1 && model.idle_wait);
    /* A new subscription during a later backoff, another mode: started
     * with the new demand. */
    model.demand = GYRO;
    model.demand_period_us = 100000;
    model_pass(&model);
    assert(model.starts == 2 && model.last_wait_ms == 100);
    model.demand = ACCEL | GYRO;
    model.start_ok = true;
    model_pass(&model);
    assert(model.starts == 3 && model.last_start_sensors == (ACCEL | GYRO) && model.reads == 1);
    /* Mode changes restart the sensor once each. */
    model.demand = ACCEL;
    model_pass(&model);
    model.demand = GYRO;
    model_pass(&model);
    model.demand_period_us = 20000;
    model_pass(&model);
    assert(model.starts == 6 && model.reads == 4 && model.last_start_sensors == GYRO);
}

static void test_sampler_bounded_waits(void)
{
    /* Every failure waits at least ROUNDIE_MOTION_RETRY_MIN_MS and at most
     * ROUNDIE_MOTION_RETRY_MAX_MS: no back-to-back retries, no unbounded
     * silence while the demand lasts. */
    sampler_model_t model;
    model_init(&model);
    model.demand = ACCEL;
    model.demand_period_us = 20000;
    model_pass(&model);
    model.read_result = ROUNDIE_MOTION_READ_FAILED;
    for (uint32_t i = 0; i < 50; i++) {
        model_pass(&model);
        assert(model.last_wait_ms >= ROUNDIE_MOTION_RETRY_MIN_MS && model.last_wait_ms <= ROUNDIE_MOTION_RETRY_MAX_MS);
    }
    model.read_result = ROUNDIE_MOTION_READ_OK;
    model_pass(&model);
    assert(model.last_wait_ms == 0 && model.state.retry_ms == 0);
}

int main(void)
{
    test_sampler_start_retry();
    test_sampler_stop_retry();
    test_sampler_driver_stopped();
    test_sampler_demand_during_backoff();
    test_sampler_bounded_waits();
    test_configure();
    test_admit();
    test_demand_pause();
    test_sample();
    test_convert();
    test_gyro_fill();
    test_rate_code();
    test_settle_and_timestamp();
    test_hold_for_gyro();
    printf("test_rep4_motion: PASS\n");
    return 0;
}
