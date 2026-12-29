/* ABI 4 motion service diagnostic application (EXPERIMENTAL; ABI 4 is not
 * frozen; docs/rep4-diag.md, docs/device-services.md section 12.9).
 *
 * Built only from the public SDK: one ELF for every board. The sensors, the
 * period range and the ranges are learnt at run time. The device is assumed
 * to lie still during the run (the gravity and rest checks).
 *
 * on_start: discovery, describe and argument checks, then the phases:
 *   ACCEL  accelerometer at period 1 us (granted: the minimum) for
 *          ACCEL_SAMPLES samples: validity, gravity magnitude, no full-scale
 *          reading, z spread below 100 mg, sequence,
 *          interval, latency, latest(), a second subscription BUSY; close,
 *          then latest() UNAVAILABLE and no event for QUIET_US.
 *   BOTH   accelerometer and gyroscope (when present) at BOTH_PERIOD_US for
 *          BOTH_SAMPLES samples: both valid, rotation small at rest.
 *   GYRO   the gyroscope alone (when present), as BOTH: the gyroscope valid,
 *          the accelerometer masked.
 *   PAUSE  accelerometer again; logs "DIAG motion ready for suspend". The host
 *          suspends and resumes the application: no sample is delivered while
 *          suspended, the first after resume carries REP_EVENT_F_GAP and was
 *          taken after on_resume.
 *   IDLE   no subscription for IDLE_US; logs "DIAG motion ready for idle
 *          load": the host measures the same load without motion.
 *   LOAD   both sensors at the minimum period for LOAD_SAMPLES samples; logs
 *          "DIAG motion ready for load". The host loads the GUI and the shared
 *          I2C bus meanwhile; the phase records sample to callback latency and
 *          late intervals. Then the report.
 * Each phase records the time from subscribe() to its first sample.
 * The result goes to "motion.txt" through the storage service; the host reads
 * it with RE1 APPDATA, so no log line decides it.
 *
 * The report is two files (RE1 APPDATA returns at most 640 bytes):
 * motion.txt, one "key=value" per line: instance, pass, fail, failed, phase,
 * features, sensors, period_min_us, period_max_us, accel_range_mg,
 * gyro_range_dps, samples, coalesced, granted_us, interval_min_us,
 * interval_mean_us, interval_max_us, latency_mean_us, latency_max_us,
 * accel_x, accel_y, accel_z, magnitude_mg, gyro_x, gyro_y, gyro_z,
 * gyro_max_ddps, z_min, z_max, repeats, after_close, paused_events, gap_us, latest_ns,
 * done=1; then motion2.txt: instance, first_accel_us, first_both_us, first_gyro_us, first_load_us, gyro_samples, load_samples,
 * load_latency_mean_us, load_latency_max_us, load_interval_max_us, load_late, done=1. */
#include "rep/rep4.h"
#include "rep/rep4_motion.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_MOTION, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 70000000U
#define ACCEL_SAMPLES 100U
#define BOTH_PERIOD_US 100000U
#define BOTH_SAMPLES 20U
#define QUIET_US 500000U
#define LATEST_CALLS 200U
#define FAILED_NAMES 160U
#define REPORT_BYTES 1000U
#define LOAD_SAMPLES 1000U
#define IDLE_US 12000000U

enum {
    PHASE_START = 0,
    PHASE_ACCEL,
    PHASE_QUIET, /* closed: no event may follow */
    PHASE_BOTH,
    PHASE_PAUSE, /* waiting for the host's suspend and resume */
    PHASE_GYRO,
    PHASE_IDLE, /* no subscription: the host measures the load without motion */
    PHASE_LOAD, /* the host loads the GUI and the I2C bus */
    PHASE_DONE,
};

static const rep_core_v1_t *core;
static const rep_motion_service_v1_t *motion;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t phase;
    uint32_t features;
    rep_motion_info_t info;
    uint32_t samples;      /* in the current phase */
    uint32_t total;
    uint32_t coalesced;
    uint32_t granted_us;
    uint32_t last_sequence;
    uint64_t last_sampled_us;
    uint64_t interval_min_us;
    uint64_t interval_sum_us;
    uint32_t intervals;
    uint64_t interval_max_us;
    uint64_t latency_sum_us;
    uint64_t latency_max_us;
    int64_t accel_sum[3];
    uint32_t accel_count;
    int64_t gyro_sum[3];
    uint32_t gyro_count;
    uint32_t gyro_max_ddps;
    int32_t z_min;          /* accelerometer phase */
    int32_t z_max;
    uint32_t repeats;       /* samples equal to the one before, all six axes */
    uint32_t first_bad;     /* index (1-based) of the first sample with a full-scale axis */
    uint32_t bad;           /* samples with an axis at full scale */
    rep_motion_sample_event_t previous;
    uint32_t after_close;
    uint32_t paused_events;
    uint32_t suspended;
    uint32_t resumed;
    uint64_t resumed_us;
    int64_t gap_us;        /* resume to the first sample after it */
    uint32_t latest_ns;
    uint64_t subscribed_us;    /* when the current phase subscribed */
    int64_t first_us[PHASE_DONE]; /* subscribe to the first sample, per phase */
    uint32_t gyro_samples;
    /* E5b.2 diagnosis: BOTH samples without GYRO_VALID; the first one's
     * index (1-based), time after the subscription and flags. */
    uint32_t gyro_invalid;
    uint32_t gyro_invalid_first;
    int64_t gyro_invalid_us;
    uint32_t gyro_invalid_flags;
    uint64_t load_latency_sum_us;
    uint64_t load_latency_max_us;
    uint64_t load_interval_max_us;
    uint32_t load_late;        /* intervals above 1.5 periods */
    uint64_t load_previous_us;
    rep_handle_t subscription;
    rep_handle_t quiet;
    rep_handle_t timeout;
    rep_handle_t report_write;
    rep_handle_t second_write;
    rep_handle_t idle;
} diag;

static char report[REPORT_BYTES];
static uint32_t report_length;

/* ---- text ------------------------------------------------------------- */

static void text(char *out, uint32_t capacity, uint32_t *length, const char *value)
{
    while (*value != '\0' && *length + 1U < capacity) {
        out[*length] = *value;
        (*length)++;
        value++;
    }
}

static void number(char *out, uint32_t capacity, uint32_t *length, int64_t value)
{
    char digits[20];
    uint32_t count = 0;
    uint64_t magnitude = value < 0 ? (uint64_t)(-(value + 1)) + 1U : (uint64_t)value;
    if (value < 0) {
        text(out, capacity, length, "-");
    }
    do {
        digits[count] = (char)('0' + (int)(magnitude % 10U));
        count++;
        magnitude /= 10U;
    } while (magnitude != 0 && count < sizeof(digits));
    while (count > 0 && *length + 1U < capacity) {
        count--;
        out[*length] = digits[count];
        (*length)++;
    }
}

static void field(const char *name, int64_t value)
{
    text(report, sizeof(report), &report_length, name);
    text(report, sizeof(report), &report_length, "=");
    number(report, sizeof(report), &report_length, value);
    text(report, sizeof(report), &report_length, "\n");
}

static void log_line(const char *value)
{
    char line[REP_LOG_MAX_BYTES];
    uint32_t length = 0;
    text(line, sizeof(line), &length, value);
    (void)core->log(instance, REP_LOG_INFO, line, length);
}

static void check(const char *name, int condition)
{
    if (condition) {
        diag.pass++;
        return;
    }
    diag.fail++;
    if (diag.failed_length != 0) {
        text(diag.failed, sizeof(diag.failed), &diag.failed_length, ",");
    }
    text(diag.failed, sizeof(diag.failed), &diag.failed_length, name);
}

static uint64_t now_us(void)
{
    uint64_t now = 0;
    (void)core->monotonic_us(instance, &now);
    return now;
}

static void copy(void *to, const void *from, uint32_t length)
{
    uint8_t *out = to;
    const uint8_t *in = from;
    for (uint32_t i = 0; i < length; i++) {
        out[i] = in[i];
    }
}

/* ---- report ----------------------------------------------------------- */

static int64_t mean(int64_t sum, uint32_t count)
{
    return count == 0 ? 0 : sum / (int64_t)count;
}

static uint32_t root(uint64_t value)
{
    uint64_t low = 0;
    uint64_t high = 65536;
    while (low < high) {
        uint64_t middle = (low + high + 1U) / 2U;
        if (middle * middle <= value) {
            low = middle;
        } else {
            high = middle - 1U;
        }
    }
    return (uint32_t)low;
}

static uint32_t magnitude_mg(void)
{
    int64_t x = mean(diag.accel_sum[0], diag.accel_count);
    int64_t y = mean(diag.accel_sum[1], diag.accel_count);
    int64_t z = mean(diag.accel_sum[2], diag.accel_count);
    return root((uint64_t)(x * x + y * y + z * z));
}

static void write_report(void)
{
    if (diag.report_write != 0) {
        return;
    }
    report_length = 0;
    field("instance", instance);
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("phase", diag.phase);
    field("features", diag.features);
    field("sensors", diag.info.sensors);
    field("period_min_us", diag.info.period_min_us);
    field("period_max_us", diag.info.period_max_us);
    field("accel_range_mg", diag.info.accel_range_mg);
    field("gyro_range_dps", diag.info.gyro_range_dps);
    field("samples", diag.total);
    field("coalesced", diag.coalesced);
    field("granted_us", diag.granted_us);
    field("interval_min_us", (int64_t)diag.interval_min_us);
    field("interval_mean_us", mean((int64_t)diag.interval_sum_us, diag.intervals));
    field("interval_max_us", (int64_t)diag.interval_max_us);
    field("latency_mean_us", mean((int64_t)diag.latency_sum_us, diag.total));
    field("latency_max_us", (int64_t)diag.latency_max_us);
    field("accel_x", mean(diag.accel_sum[0], diag.accel_count));
    field("accel_y", mean(diag.accel_sum[1], diag.accel_count));
    field("accel_z", mean(diag.accel_sum[2], diag.accel_count));
    field("magnitude_mg", magnitude_mg());
    field("gyro_x", mean(diag.gyro_sum[0], diag.gyro_count));
    field("gyro_y", mean(diag.gyro_sum[1], diag.gyro_count));
    field("gyro_z", mean(diag.gyro_sum[2], diag.gyro_count));
    field("gyro_max_ddps", diag.gyro_max_ddps);
    field("z_min", diag.z_min);
    field("z_max", diag.z_max);
    field("repeats", diag.repeats);
    field("bad", diag.bad);
    field("first_bad", diag.first_bad);
    field("after_close", diag.after_close);
    field("paused_events", diag.paused_events);
    field("gap_us", diag.gap_us);
    field("latest_ns", diag.latest_ns);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "motion.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG motion report-write FAIL");
    }
}

/* After motion.txt: the second file. */
static void write_second(void)
{
    report_length = 0;
    field("instance", instance);
    field("first_accel_us", diag.first_us[PHASE_ACCEL]);
    field("first_both_us", diag.first_us[PHASE_BOTH]);
    field("first_gyro_us", diag.first_us[PHASE_GYRO]);
    field("first_load_us", diag.first_us[PHASE_LOAD]);
    field("gyro_samples", diag.gyro_samples);
    field("gyro_invalid", diag.gyro_invalid);
    field("gyro_invalid_first", diag.gyro_invalid_first);
    field("gyro_invalid_us", diag.gyro_invalid_us);
    field("gyro_invalid_flags", diag.gyro_invalid_flags);
    field("load_samples", diag.phase == PHASE_DONE ? LOAD_SAMPLES : 0);
    field("load_latency_mean_us", mean((int64_t)diag.load_latency_sum_us, LOAD_SAMPLES));
    field("load_latency_max_us", (int64_t)diag.load_latency_max_us);
    field("load_interval_max_us", (int64_t)diag.load_interval_max_us);
    field("load_late", diag.load_late);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "motion2.txt", report, report_length, &diag.second_write) != REP_OK) {
        log_line("DIAG motion report-write FAIL");
    }
}

static void finish(void)
{
    diag.phase = PHASE_DONE;
    write_report();
}

/* ---- phases ----------------------------------------------------------- */

static int32_t subscribe(uint32_t sensors, uint32_t period_us)
{
    diag.samples = 0;
    diag.last_sampled_us = 0;
    diag.last_sequence = 0;
    diag.subscribed_us = now_us();
    return motion->subscribe(instance, sensors, period_us, &diag.subscription);
}

static void close_subscription(void)
{
    check("close", core->handle_close(instance, diag.subscription) == REP_OK);
    diag.subscription = 0;
}

static void start_accel(void)
{
    diag.phase = PHASE_ACCEL;
    check("subscribe-accel", subscribe(REP_MOTION_SENSOR_ACCEL, 1U) == REP_OK && diag.subscription != 0);
    rep_handle_t second = 0;
    check("subscribe-busy", motion->subscribe(instance, REP_MOTION_SENSOR_ACCEL, 100000U, &second) ==
                                REP_ERR_BUSY && second == 0);
}

static void start_both(void)
{
    diag.phase = PHASE_BOTH;
    uint32_t sensors = diag.info.sensors & (REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO);
    check("subscribe-both", subscribe(sensors, BOTH_PERIOD_US) == REP_OK);
}

static void start_gyro(void)
{
    diag.phase = PHASE_GYRO;
    check("subscribe-gyro", subscribe(REP_MOTION_SENSOR_GYRO, BOTH_PERIOD_US) == REP_OK);
}

static void start_idle(void)
{
    diag.phase = PHASE_IDLE;
    check("idle-timer", core->timer_start(instance, IDLE_US, REP_TIMER_F_ONE_SHOT, &diag.idle) == REP_OK);
    log_line("DIAG motion ready for idle load");
}

static void start_load(void)
{
    diag.phase = PHASE_LOAD;
    uint32_t sensors = diag.info.sensors & (REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO);
    check("subscribe-load", subscribe(sensors, diag.info.period_min_us) == REP_OK);
    log_line("DIAG motion ready for load");
}

static void start_pause(void)
{
    diag.phase = PHASE_PAUSE;
    check("subscribe-pause", subscribe(REP_MOTION_SENSOR_ACCEL, diag.info.period_min_us) == REP_OK);
    log_line("DIAG motion ready for suspend");
}

static void sample_event(const rep_event_v4_t *event)
{
    if (diag.phase == PHASE_QUIET || event->handle != diag.subscription || diag.subscription == 0) {
        diag.after_close++;
        return;
    }
    if (diag.suspended) {
        diag.paused_events++;
        return;
    }
    rep_motion_sample_event_t payload;
    check("event-length", event->payload_length == sizeof(payload));
    copy(&payload, event->data, sizeof(payload));
    uint64_t now = now_us();
    uint64_t latency = now >= event->monotonic_us ? now - event->monotonic_us : 0;
    diag.latency_sum_us += latency;
    if (latency > diag.latency_max_us) {
        diag.latency_max_us = latency;
    }
    if ((event->flags & REP_EVENT_F_COALESCED) != 0) {
        diag.coalesced++;
    }
    if (diag.samples > 0) {
        check("sequence", event->revision > diag.last_sequence);
        uint64_t interval = event->monotonic_us - diag.last_sampled_us;
        if ((event->flags & REP_EVENT_F_COALESCED) == 0 && (event->flags & REP_EVENT_F_GAP) == 0) {
            if (diag.intervals == 0 || interval < diag.interval_min_us) {
                diag.interval_min_us = interval;
            }
            if (interval > diag.interval_max_us) {
                diag.interval_max_us = interval;
            }
            diag.interval_sum_us += interval;
            diag.intervals++;
        }
    }
    diag.last_sequence = event->revision;
    diag.last_sampled_us = event->monotonic_us;
    if (diag.samples == 0 && diag.phase < PHASE_DONE && (event->flags & REP_EVENT_F_GAP) == 0) {
        diag.first_us[diag.phase] = (int64_t)event->monotonic_us - (int64_t)diag.subscribed_us;
    }
    diag.samples++;
    diag.total++;

    if (diag.phase == PHASE_GYRO) {
        /* Requested alone: the gyroscope valid, the accelerometer masked. */
        check("gyro-only", (payload.flags & REP_MOTION_GYRO_VALID) != 0 &&
                               (payload.flags & REP_MOTION_ACCEL_VALID) == 0);
        check("gyro-only-rest", payload.gyro_ddps[0] < 100 && payload.gyro_ddps[0] > -100 &&
                                    payload.gyro_ddps[1] < 100 && payload.gyro_ddps[1] > -100 &&
                                    payload.gyro_ddps[2] < 100 && payload.gyro_ddps[2] > -100);
        diag.gyro_samples++;
        if (diag.samples == BOTH_SAMPLES) {
            close_subscription();
            start_pause();
        }
        return;
    }
    if (diag.phase == PHASE_LOAD) {
        check("load-valid", (payload.flags & REP_MOTION_ACCEL_VALID) != 0);
        diag.load_latency_sum_us += latency;
        if (latency > diag.load_latency_max_us) {
            diag.load_latency_max_us = latency;
        }
        if (diag.samples > 1U) {
            uint64_t interval = event->monotonic_us - diag.load_previous_us;
            if (interval > diag.load_interval_max_us) {
                diag.load_interval_max_us = interval;
            }
            if (interval * 2U > (uint64_t)diag.info.period_min_us * 3U) {
                diag.load_late++;
            }
        }
        diag.load_previous_us = event->monotonic_us;
        if (diag.samples == LOAD_SAMPLES) {
            close_subscription();
            finish();
        }
        return;
    }

    check("accel-valid", (payload.flags & REP_MOTION_ACCEL_VALID) != 0);
    if (diag.total > 1U && payload.accel_mg[0] == diag.previous.accel_mg[0] &&
        payload.accel_mg[1] == diag.previous.accel_mg[1] && payload.accel_mg[2] == diag.previous.accel_mg[2] &&
        payload.gyro_ddps[0] == diag.previous.gyro_ddps[0] && payload.gyro_ddps[1] == diag.previous.gyro_ddps[1] &&
        payload.gyro_ddps[2] == diag.previous.gyro_ddps[2]) {
        diag.repeats++;
    }
    diag.previous = payload;
    for (uint32_t i = 0; i < 3U; i++) {
        if (payload.accel_mg[i] <= -7999 || payload.accel_mg[i] >= 7999) {
            if (diag.bad == 0) {
                diag.first_bad = diag.total;
            }
            diag.bad++;
            break;
        }
    }
    if (diag.phase == PHASE_ACCEL) {
        if (diag.samples == 1U || payload.accel_mg[2] < diag.z_min) {
            diag.z_min = payload.accel_mg[2];
        }
        if (diag.samples == 1U || payload.accel_mg[2] > diag.z_max) {
            diag.z_max = payload.accel_mg[2];
        }
    }
    for (uint32_t i = 0; i < 3U; i++) {
        diag.accel_sum[i] += payload.accel_mg[i];
    }
    diag.accel_count++;
    if (diag.phase == PHASE_ACCEL) {
        if (diag.samples == 1U) {
            diag.granted_us = payload.period_us;
            check("granted-min", payload.period_us == diag.info.period_min_us);
        }
        check("accel-only", (payload.flags & REP_MOTION_GYRO_VALID) == 0);
        if (diag.samples == ACCEL_SAMPLES) {
            rep_motion_sample_t latest;
            latest.struct_size = sizeof(latest);
            uint64_t begin = now_us();
            int32_t status = REP_OK;
            for (uint32_t i = 0; i < LATEST_CALLS && status == REP_OK; i++) {
                status = motion->latest(instance, &latest);
            }
            diag.latest_ns = (uint32_t)((now_us() - begin) * 1000U / LATEST_CALLS);
            check("latest", status == REP_OK && latest.sequence >= event->revision &&
                                (latest.flags & REP_MOTION_ACCEL_VALID) != 0 &&
                                latest.period_us == diag.info.period_min_us);
            uint32_t magnitude = magnitude_mg();
            check("gravity", magnitude >= 800U && magnitude <= 1200U);
            /* At rest: no full-scale reading, little spread. */
            check("full-scale", diag.bad == 0);
            check("rest-spread", diag.z_max - diag.z_min < 100);
            close_subscription();
            check("latest-closed", motion->latest(instance, &latest) == REP_ERR_UNAVAILABLE &&
                                       latest.sequence == 0);
            diag.phase = PHASE_QUIET;
            check("quiet-timer", core->timer_start(instance, QUIET_US, REP_TIMER_F_ONE_SHOT, &diag.quiet) == REP_OK);
        }
    } else if (diag.phase == PHASE_BOTH) {
        check("granted-both", payload.period_us == BOTH_PERIOD_US);
        if ((diag.info.sensors & REP_MOTION_SENSOR_GYRO) != 0) {
            check("gyro-valid", (payload.flags & REP_MOTION_GYRO_VALID) != 0);
            if ((payload.flags & REP_MOTION_GYRO_VALID) == 0) {
                if (diag.gyro_invalid == 0) {
                    diag.gyro_invalid_first = diag.samples;
                    diag.gyro_invalid_us = (int64_t)event->monotonic_us - (int64_t)diag.subscribed_us;
                    diag.gyro_invalid_flags = payload.flags;
                }
                diag.gyro_invalid++;
            }
            for (uint32_t i = 0; i < 3U; i++) {
                diag.gyro_sum[i] += payload.gyro_ddps[i];
                uint32_t size = payload.gyro_ddps[i] < 0 ? (uint32_t)(-(int32_t)payload.gyro_ddps[i])
                                                         : (uint32_t)payload.gyro_ddps[i];
                if (size > diag.gyro_max_ddps) {
                    diag.gyro_max_ddps = size;
                }
            }
            diag.gyro_count++;
        }
        if (diag.samples == BOTH_SAMPLES) {
            /* At rest: below 10 degree per second on every axis. */
            check("gyro-rest", diag.gyro_max_ddps < 100U);
            close_subscription();
            if ((diag.info.sensors & REP_MOTION_SENSOR_GYRO) != 0) {
                start_gyro();
            } else {
                start_pause();
            }
        }
    } else if (diag.phase == PHASE_PAUSE && diag.resumed) {
        diag.gap_us = (int64_t)event->monotonic_us - (int64_t)diag.resumed_us;
        check("resume-gap", (event->flags & REP_EVENT_F_GAP) != 0);
        check("resume-fresh", event->monotonic_us >= diag.resumed_us);
        check("paused-none", diag.paused_events == 0);
        close_subscription();
        start_idle();
    }
}

/* ---- callbacks -------------------------------------------------------- */

static void describe_checks(void)
{
    rep_motion_info_t *info = &diag.info;
    info->struct_size = sizeof(*info);
    check("describe", motion->describe(instance, info) == REP_OK);
    check("describe-sensors", (info->sensors & REP_MOTION_SENSOR_ACCEL) != 0 &&
                                  (info->sensors & ~(REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO)) == 0);
    check("describe-features", ((diag.features & REP_MOTION_F_GYRO) != 0) ==
                                   ((info->sensors & REP_MOTION_SENSOR_GYRO) != 0));
    check("describe-periods", info->period_min_us > 0 && info->period_min_us <= info->period_max_us);
    check("describe-ranges", info->accel_range_mg >= 2000U &&
                                 ((info->sensors & REP_MOTION_SENSOR_GYRO) == 0) == (info->gyro_range_dps == 0));
    rep_motion_info_t small;
    small.struct_size = 8;
    check("describe-small", motion->describe(instance, &small) == REP_ERR_INVALID);
    rep_motion_sample_t latest;
    latest.struct_size = sizeof(latest);
    check("latest-none", motion->latest(instance, &latest) == REP_ERR_UNAVAILABLE && latest.flags == 0);
    rep_handle_t handle = 1;
    check("subscribe-zero", motion->subscribe(instance, 0, 100000U, &handle) == REP_ERR_INVALID && handle == 0);
    check("subscribe-unknown", motion->subscribe(instance, 0x4U, 100000U, &handle) == REP_ERR_INVALID);
    check("subscribe-period", motion->subscribe(instance, REP_MOTION_SENSOR_ACCEL, 0, &handle) == REP_ERR_INVALID);
    if ((info->sensors & REP_MOTION_SENSOR_GYRO) == 0) {
        check("subscribe-absent", motion->subscribe(instance, REP_MOTION_SENSOR_GYRO, 100000U, &handle) ==
                                      REP_ERR_UNSUPPORTED);
    }
}

static int32_t init(const rep_context_v4_t *context)
{
    instance = context->instance;
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    const void *table = (const void *)0;
    if (core->service_get(instance, REP_SVC_STORAGE, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    storage = table;
    if (core->timer_start(instance, TIMEOUT_US, REP_TIMER_F_ONE_SHOT, &diag.timeout) != REP_OK) {
        return REP_ERR_LIMIT;
    }
    rep_service_info_t info;
    info.struct_size = sizeof(info);
    if (core->service_info(instance, REP_SVC_MOTION, &info) != REP_OK || info.state != REP_SVC_PRESENT) {
        /* No motion sensor on this device: nothing to check, and no fault. */
        finish();
        return REP_OK;
    }
    diag.features = info.features[0];
    table = (const void *)0;
    check("motion-get", core->service_get(instance, REP_SVC_MOTION, 1, 0, &table) == REP_OK);
    motion = table;
    if (motion == (const void *)0) {
        finish();
        return REP_OK;
    }
    check("motion-table", motion->header.service == REP_SVC_MOTION && motion->header.struct_size >= sizeof(*motion));
    describe_checks();
    start_accel();
    log_line("DIAG motion started");
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_MOTION && event->kind == REP_MOTION_EVENT_SAMPLE) {
        sample_event(event);
    } else if (event->service == REP_SVC_CORE && event->handle == diag.quiet && diag.quiet != 0) {
        (void)core->handle_close(instance, diag.quiet);
        diag.quiet = 0;
        check("quiet", diag.after_close == 0);
        start_both();
    } else if (event->service == REP_SVC_CORE && event->handle == diag.idle && diag.idle != 0) {
        (void)core->handle_close(instance, diag.idle);
        diag.idle = 0;
        start_load();
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        check("timeout", diag.phase == PHASE_DONE);
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        if (event->status == REP_OK) {
            write_second();
        } else {
            log_line("DIAG motion report-write FAIL");
        }
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.second_write) {
        (void)core->handle_close(instance, diag.second_write);
        log_line(event->status == REP_OK ? "DIAG motion report written" : "DIAG motion report-write FAIL");
    }
    return REP_OK;
}

static int32_t on_suspend(const rep_context_v4_t *context)
{
    (void)context;
    diag.suspended = diag.phase == PHASE_PAUSE ? 1U : 0U;
    return REP_OK;
}

static int32_t on_resume(const rep_context_v4_t *context)
{
    (void)context;
    if (diag.suspended) {
        diag.suspended = 0;
        diag.resumed = 1;
        diag.resumed_us = now_us();
    }
    return REP_OK;
}

static int32_t lifecycle(const rep_context_v4_t *context)
{
    (void)context;
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    REP4_ABI, sizeof(rep_descriptor_v4_t), init, start, on_event, on_suspend, on_resume, lifecycle, lifecycle,
};

__attribute__((visibility("default")))
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    if (table == (const rep_core_v1_t *)0 || table->header.service != REP_SVC_CORE || table->header.major != 1 ||
        table->header.struct_size < sizeof(rep_table_header_t)) {
        return (const rep_descriptor_v4_t *)0;
    }
    core = table;
    return &descriptor;
}
