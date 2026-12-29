/* REP ABI 4 time service, major 1 (REP_SVC_TIME), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * now() gives the local wall time (docs/device-services.md section 12.11).
 * REP_ERR_UNAVAILABLE (struct zeroed) while no trusted time is known. Events
 * (minute, time or zone change) are not provided by minor 0. */
#ifndef REP_REP4_TIME_H
#define REP_REP4_TIME_H

#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define REP_TIME_VALID UINT32_C(0x01)

typedef struct {
    uint32_t struct_size;
    uint32_t flags;        /* REP_TIME_VALID */
    uint32_t days;         /* local days since 1970-01-01 */
    uint32_t ms_of_day;    /* local milliseconds since midnight */
    int32_t utc_offset_s;  /* local minus UTC, seconds */
    uint32_t reserved;
} rep_time_t;

typedef struct {
    rep_table_header_t header; /* service REP_SVC_TIME, major 1, minor 0 */
    int32_t (*now)(uint32_t instance, rep_time_t *out);
} rep_time_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_time_t) == 24, "time");
REP_STATIC_ASSERT(sizeof(rep_time_service_v1_t) == 16 + sizeof(void *), "time v1 table");

#ifdef __cplusplus
}
#endif

#endif
