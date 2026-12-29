/* REP ABI 4 motion service, major 1 (REP_SVC_MOTION), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * Acceleration and rotation rate in the screen's frame (docs/device-services.md
 * section 12.9), whatever the sensor or its mounting: +x to the right of the
 * displayed image, +y towards its top, +z out of the screen. Lying flat with
 * the screen up, the accelerometer reads about +1000 mg on z (it measures the
 * reaction to gravity). Rotation follows the right-hand rule about each axis.
 *
 * The sensor runs only while a subscription holds it. subscribe() chooses the
 * sensors and a sampling period; the system clamps the period to describe()'s
 * [period_min_us, period_max_us] and reports the granted one in each sample.
 * Samples arrive as REP_MOTION_EVENT_SAMPLE state events: only the latest
 * one waits, an undelivered one is replaced and marked
 * REP_EVENT_F_COALESCED, so a slow application never sees old samples.
 * While the application is suspended the sensor stops; after resume sampling
 * restarts and the first sample comes with REP_EVENT_F_GAP. Closing the handle
 * (core handle_close) stops the sensor; at stop the system closes it.
 *
 * Gyroscope samples cost more energy than acceleration: ask only for the
 * sensors used, at the longest period that serves. */
#ifndef REP_REP4_MOTION_H
#define REP_REP4_MOTION_H
#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Feature word 0: the sensors this device has. Derived recognitions
 * (orientation, tap, wake on motion, steps) are not offered in minor 0. */
#define REP_MOTION_F_ACCEL UINT32_C(0x01)
#define REP_MOTION_F_GYRO UINT32_C(0x02)

/* Sensor masks for subscribe() and rep_motion_info_t.sensors. */
#define REP_MOTION_SENSOR_ACCEL UINT32_C(0x01)
#define REP_MOTION_SENSOR_GYRO UINT32_C(0x02)

typedef struct {
    uint32_t struct_size;
    uint32_t sensors;        /* REP_MOTION_SENSOR_* present */
    uint32_t period_min_us;  /* shortest sampling period granted */
    uint32_t period_max_us;  /* longest sampling period granted */
    uint16_t accel_range_mg; /* readings saturate at +/- this */
    uint16_t gyro_range_dps; /* readings saturate at +/- this; 0 without a gyroscope */
    uint32_t reserved;
} rep_motion_info_t;

/* rep_motion_sample_t.flags and the event's flags */
#define REP_MOTION_ACCEL_VALID UINT32_C(0x01)
#define REP_MOTION_GYRO_VALID UINT32_C(0x02)

typedef struct {
    uint32_t struct_size;
    uint32_t flags;        /* REP_MOTION_*_VALID */
    uint32_t sequence;     /* increases with every sample */
    uint32_t period_us;    /* the granted sampling period */
    int16_t accel_mg[3];   /* x, y, z in milli-g, with ACCEL_VALID */
    int16_t gyro_ddps[3];  /* x, y, z in 0.1 degree per second, with GYRO_VALID */
    uint32_t reserved;
    uint64_t sampled_us;   /* monotonic time of the sample (core monotonic_us) */
} rep_motion_sample_t;

#define REP_MOTION_EVENT_SAMPLE UINT16_C(0x0100)

/* Payload of REP_MOTION_EVENT_SAMPLE (payload_length 20); the event's
 * revision is the sample's sequence, its monotonic_us the sample time. */
typedef struct {
    int16_t accel_mg[3];
    int16_t gyro_ddps[3];
    uint32_t flags;     /* REP_MOTION_*_VALID */
    uint32_t period_us; /* the granted sampling period */
} rep_motion_sample_event_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_MOTION, major 1 */
    int32_t (*describe)(uint32_t instance, rep_motion_info_t *out);
    /* Starts the sensors in `sensors` (REP_MOTION_SENSOR_*) at about
     * `period_us`, clamped to the described range. REP_ERR_INVALID for 0 or
     * unknown bits or period 0, REP_ERR_UNSUPPORTED for an absent sensor,
     * REP_ERR_BUSY when this instance already holds a motion subscription,
     * REP_ERR_LIMIT when no subscription or event record is free. */
    int32_t (*subscribe)(uint32_t instance, uint32_t sensors, uint32_t period_us, rep_handle_t *out);
    /* A copy of the latest sample of this instance's subscription;
     * REP_ERR_UNAVAILABLE (struct zeroed) before the first one or without a
     * subscription. Never touches the sensor. */
    int32_t (*latest)(uint32_t instance, rep_motion_sample_t *out);
} rep_motion_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_motion_info_t) == 24, "motion info");
REP_STATIC_ASSERT(sizeof(rep_motion_sample_t) == 40, "motion sample");
REP_STATIC_ASSERT(offsetof(rep_motion_sample_t, accel_mg) == 16, "motion sample accel");
REP_STATIC_ASSERT(offsetof(rep_motion_sample_t, sampled_us) == 32, "motion sample time");
REP_STATIC_ASSERT(sizeof(rep_motion_sample_event_t) == 20, "motion sample event");
REP_STATIC_ASSERT(sizeof(rep_motion_service_v1_t) == 16 + 3 * sizeof(void *), "motion v1 table");

#ifdef __cplusplus
}
#endif
#endif
