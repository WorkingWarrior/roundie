/* REP ABI 4 power service, major 1 (REP_SVC_POWER), minor 1.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * Battery and power source state (docs/device-services.md section 12.10).
 * The application never learns which chip or board measures it: what this
 * device can report is in the feature bits of service_info (REP_POWER_F_*),
 * and each reading says whether it is valid now (REP_POWER_*_VALID).
 *
 * The system samples the battery on its own schedule (every 5 s on the
 * current boards); battery() returns the latest sample and never touches the
 * hardware. A subscription receives REP_POWER_EVENT_BATTERY as a state event
 * (section 9.2): the latest value, an undelivered one replaced and marked
 * REP_EVENT_F_COALESCED. The first event, with the current state, follows the
 * subscription as soon as a sample exists. Later events come when a flag
 * changes, the percent changes, or a value moves by its dead band
 * (REP_POWER_DEADBAND_*). LOW and CRITICAL have hysteresis: they set at or
 * below REP_POWER_LOW_PERCENT / _CRITICAL_PERCENT and clear only at or above
 * the threshold plus REP_POWER_HYSTERESIS_PERCENT.
 *
 * While the application is suspended the subscription keeps the latest
 * update; it is delivered with REP_EVENT_F_GAP after resume. At stop the
 * handle is closed by the system.
 *
 * Minor 1: leases (section 11). A lease asks the system to keep the screen
 * on (REP_POWER_LEASE_KEEP_SCREEN_ON) or to use a brightness
 * (REP_POWER_LEASE_BRIGHTNESS, value 1..100 percent); REP_POWER_F_LEASE_*
 * says which this device grants. One lease per kind per instance. A lease is
 * granted for REP_POWER_LEASE_GRANT_US; renew_lease restarts that period, but
 * never past REP_POWER_LEASE_CAP_US since the last user input (touch or
 * button), after which it expires. Release it with core handle_close (no
 * event). Otherwise it ends once, with a guaranteed REP_EVENT_COMPLETED on
 * its handle (REP_EVENT_F_TERMINAL; payload rep_power_lease_end_t, the reason
 * also in status): REP_ERR_TIMEOUT when it expired, REP_ERR_UNAVAILABLE when
 * the system revoked it (the user turned the screen off or changed the
 * brightness, the battery is low, the application was suspended). At stop
 * the system closes the handle with the others, without an event. Expiry is
 * normal, not an error. The user always
 * wins: after a user revocation the same kind is refused (REP_ERR_DENIED)
 * for the rest of the instance; on a CRITICAL battery, and for keep-on on a
 * LOW one while not charging, leases are refused (REP_ERR_UNAVAILABLE). On a
 * LOW battery a brightness lease is held at most at the user's level. The
 * effect is in the display service's state (rep4_display.h). */
#ifndef REP_REP4_POWER_H
#define REP_REP4_POWER_H
#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Feature word 0: what this device can report at all. */
#define REP_POWER_F_BATTERY UINT32_C(0x01)     /* a battery reading exists */
#define REP_POWER_F_PERCENT UINT32_C(0x02)     /* state of charge */
#define REP_POWER_F_VOLTAGE UINT32_C(0x04)
#define REP_POWER_F_CURRENT UINT32_C(0x08)
#define REP_POWER_F_TEMPERATURE UINT32_C(0x10)
#define REP_POWER_F_SOURCE UINT32_C(0x20)      /* EXTERNAL_POWER is sensed, set and clear */
#define REP_POWER_F_FULL UINT32_C(0x40)        /* FULL is reported by the charger */
#define REP_POWER_F_LEASE_KEEP_SCREEN_ON UINT32_C(0x80) /* minor 1 */
#define REP_POWER_F_LEASE_BRIGHTNESS UINT32_C(0x100)    /* minor 1 */

/* rep_power_battery_t.flags and the event's flags. */
#define REP_POWER_PRESENT UINT32_C(0x0001)        /* a battery is connected */
#define REP_POWER_CHARGING UINT32_C(0x0002)       /* being charged now */
#define REP_POWER_EXTERNAL_POWER UINT32_C(0x0004) /* runs from USB; without F_SOURCE
                                                     only known while CHARGING */
#define REP_POWER_FULL UINT32_C(0x0008)           /* charge complete (F_FULL) */
#define REP_POWER_LOW UINT32_C(0x0010)
#define REP_POWER_CRITICAL UINT32_C(0x0020)
#define REP_POWER_PERCENT_VALID UINT32_C(0x0040)
#define REP_POWER_VOLTAGE_VALID UINT32_C(0x0080)
#define REP_POWER_CURRENT_VALID UINT32_C(0x0100)
#define REP_POWER_TEMPERATURE_VALID UINT32_C(0x0200)
#define REP_POWER_ESTIMATED UINT32_C(0x0400)      /* percent not from a calibrated gauge */

/* Informative (D9): the current policy (device-services §11, thresholds
 * PENDING). A later firmware may change any of these values without a new
 * minor; applications act on REP_POWER_LOW/_CRITICAL and on the lease's
 * events, never on these numbers. */
#define REP_POWER_LOW_PERCENT 15U
#define REP_POWER_CRITICAL_PERCENT 5U
#define REP_POWER_HYSTERESIS_PERCENT 3U
#define REP_POWER_DEADBAND_MV 20U
#define REP_POWER_DEADBAND_MA 20U
#define REP_POWER_DEADBAND_DECI_C 5U

#define REP_POWER_LEASE_KEEP_SCREEN_ON UINT32_C(1)
#define REP_POWER_LEASE_BRIGHTNESS UINT32_C(2)
/* Informative (D9): current policy, as above; renew() before the grant
 * ends, and expect the terminal COMPLETED (reason EXPIRED) at any time. */
#define REP_POWER_LEASE_GRANT_US UINT64_C(120000000) /* 2 min */
#define REP_POWER_LEASE_CAP_US UINT64_C(600000000)   /* 10 min without user input */

/* rep_power_lease_end_t.reason */
#define REP_POWER_LEASE_EXPIRED UINT16_C(1)   /* grant period or cap passed */
#define REP_POWER_LEASE_USER UINT16_C(2)      /* revoked by a user action */
#define REP_POWER_LEASE_BATTERY UINT16_C(3)   /* revoked: low or critical battery */
#define REP_POWER_LEASE_SUSPENDED UINT16_C(4) /* revoked: the application was suspended */
#define REP_POWER_LEASE_STOPPED UINT16_C(5)   /* the instance is stopping */

#define REP_POWER_TOPIC_BATTERY UINT32_C(1)
#define REP_POWER_EVENT_BATTERY UINT16_C(0x0100)

typedef struct {
    uint32_t struct_size;
    uint32_t flags;             /* REP_POWER_* */
    uint32_t revision;          /* increases with every reported change */
    uint16_t percent;           /* 0..100 with PERCENT_VALID */
    uint16_t voltage_mv;        /* with VOLTAGE_VALID */
    int16_t current_ma;         /* with CURRENT_VALID; positive while charging */
    int16_t temperature_deci_c; /* with TEMPERATURE_VALID; 0.1 degree Celsius */
    uint32_t reserved;
    uint64_t sampled_us;        /* monotonic time of the sample (core monotonic_us) */
} rep_power_battery_t;

/* Payload of REP_POWER_EVENT_BATTERY (payload_length 16). The event's
 * revision is the reading's revision; its monotonic_us is when the system
 * posted it (battery() gives the sample time, sampled_us). */
typedef struct {
    uint32_t flags;
    uint16_t percent;
    uint16_t voltage_mv;
    int16_t current_ma;
    int16_t temperature_deci_c;
    uint32_t reserved;
} rep_power_battery_event_t;

/* Payload of a lease's REP_EVENT_COMPLETED (payload_length 8). */
typedef struct {
    uint16_t kind;   /* REP_POWER_LEASE_KEEP_SCREEN_ON or _BRIGHTNESS */
    uint16_t reason; /* REP_POWER_LEASE_EXPIRED ... _STOPPED */
    uint32_t reserved;
} rep_power_lease_end_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_POWER, major 1 */
    /* The latest sample. REP_ERR_UNAVAILABLE before the first sample or while
     * the measuring chip does not answer (the struct is then zeroed). */
    int32_t (*battery)(uint32_t instance, rep_power_battery_t *out);
    /* Subscribes to `topic` (REP_POWER_TOPIC_BATTERY); flags must be 0.
     * REP_ERR_LIMIT when no subscription or event record is free. Close the
     * handle with core handle_close. */
    int32_t (*subscribe)(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out);
    /* Minor 1 (REP_HAS(table, acquire_lease)). value: 0 for keep-on, 1..100
     * for brightness. REP_ERR_UNSUPPORTED for a kind without its feature bit,
     * REP_ERR_BUSY when the instance holds that kind already, REP_ERR_LIMIT
     * when no handle or event record is free, REP_ERR_DENIED / UNAVAILABLE as
     * above. */
    int32_t (*acquire_lease)(uint32_t instance, uint32_t kind, uint32_t value, rep_handle_t *out);
    /* Restarts the grant period (capped). REP_ERR_STALE when the lease has
     * ended or was released. */
    int32_t (*renew_lease)(uint32_t instance, rep_handle_t lease);
} rep_power_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_power_battery_t) == 32, "power battery");
REP_STATIC_ASSERT(offsetof(rep_power_battery_t, sampled_us) == 24, "power battery time");
REP_STATIC_ASSERT(sizeof(rep_power_battery_event_t) == 16, "power battery event");
REP_STATIC_ASSERT(sizeof(rep_power_battery_event_t) <= REP_EVENT_DATA_SIZE, "power event fits");
REP_STATIC_ASSERT(sizeof(rep_power_lease_end_t) == 8, "power lease end");
REP_STATIC_ASSERT(sizeof(rep_power_service_v1_t) == 16 + 4 * sizeof(void *), "power v1.1 table");

#ifdef __cplusplus
}
#endif
#endif
