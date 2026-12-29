/* REP ABI 4 deadline service, major 1 (REP_SVC_DEADLINE), minor 1.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * A relative or wall-clock deadline that outlives the application (docs/device-services.md
 * section 12.11). The system owns the record, keyed by the package and `key`
 * (1..REP_DEADLINE_KEY_MAX bytes). When it is due the system shows a
 * notification and sounds a tone, with or without the application running;
 * it never runs application code. The record stays FIRED until the user
 * acknowledges the notification, then it is gone. Records survive a software
 * restart (not a power loss); removing or replacing the package drops them.
 * While one is armed the system does not enter light sleep.
 *
 *   arm     creates or replaces the key's deadline, delay_ms from now
 *           (REP_DEADLINE_DELAY_MIN_MS..REP_DEADLINE_DELAY_MAX_MS).
 *           REP_ERR_LIMIT: REP_DEADLINE_PER_PACKAGE records of this package,
 *           or the system table, are in use.
 *   read    the key's state; NONE (with REP_OK) without a record.
 *   cancel  drops an armed deadline. REP_ERR_STALE when there is none or it
 *           has fired already.
 *   arm_at  (minor 1, REP_DEADLINE_F_ABSOLUTE) creates or replaces the key's
 *           alarm at `utc_seconds` since 1970 UTC, later than now and at most
 *           7 days ahead. It is stored in flash and survives a power loss. It
 *           waits while the time is unknown, and fires late if its time
 *           passed meanwhile. REP_ERR_UNAVAILABLE while no trusted time is
 *           known.
 * REP_ERR_UNAVAILABLE for an application not run from a package. */
#ifndef REP_REP4_DEADLINE_H
#define REP_REP4_DEADLINE_H

#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define REP_DEADLINE_KEY_MAX 16U
#define REP_DEADLINE_PER_PACKAGE 4U
#define REP_DEADLINE_DELAY_MIN_MS UINT32_C(1000)
#define REP_DEADLINE_DELAY_MAX_MS UINT32_C(604800000) /* 7 days */

#define REP_DEADLINE_F_ABSOLUTE UINT32_C(0x01) /* service feature: arm_at */
#define REP_DEADLINE_STATE_ABSOLUTE UINT32_C(0x01) /* rep_deadline_state_t flags */

#define REP_DEADLINE_NONE UINT32_C(0)
#define REP_DEADLINE_ARMED UINT32_C(1)
#define REP_DEADLINE_FIRED UINT32_C(2)

typedef struct {
    uint32_t struct_size;
    uint32_t state;        /* REP_DEADLINE_NONE, ARMED or FIRED */
    uint32_t remaining_ms; /* 0 unless ARMED (also 0 while the time is unknown) */
    uint32_t flags;        /* REP_DEADLINE_STATE_ABSOLUTE */
} rep_deadline_state_t;

typedef struct {
    rep_table_header_t header; /* service REP_SVC_DEADLINE, major 1, minor 1 */
    int32_t (*arm)(uint32_t instance, const char *key, uint32_t key_length, uint32_t delay_ms);
    int32_t (*read)(uint32_t instance, const char *key, uint32_t key_length, rep_deadline_state_t *out);
    int32_t (*cancel)(uint32_t instance, const char *key, uint32_t key_length);
    int32_t (*arm_at)(uint32_t instance, const char *key, uint32_t key_length, int64_t utc_seconds); /* minor 1 */
} rep_deadline_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_deadline_state_t) == 16, "deadline state");
REP_STATIC_ASSERT(sizeof(rep_deadline_service_v1_t) == 16 + 4 * sizeof(void *), "deadline v1 table");

#ifdef __cplusplus
}
#endif

#endif
