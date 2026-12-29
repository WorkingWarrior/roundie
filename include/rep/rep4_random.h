/* REP ABI 4 random service, major 1 (REP_SVC_RANDOM), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * Random bytes and uniform integers (docs/device-services.md section 12.13),
 * available offline and with the radio off. NOT for cryptography: on the
 * device the hardware generator has no RF or SAR ADC entropy source while
 * Wi-Fi is off, so ESP-IDF calls its output pseudo-random then.
 *
 *   fill     `length` (1..REP_RANDOM_MAX) random bytes into the buffer.
 *   uniform  an integer in [minimum, maximum], both included, each value
 *            equally likely (no modulo bias).
 *
 * Refusals: REP_ERR_INVALID for a length of 0 or above REP_RANDOM_MAX, a
 * buffer outside the application's memory or minimum above maximum. */
#ifndef REP_REP4_RANDOM_H
#define REP_REP4_RANDOM_H

#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define REP_RANDOM_MAX UINT32_C(4096)

typedef struct {
    rep_table_header_t header; /* service REP_SVC_RANDOM, major 1, minor 0 */
    int32_t (*fill)(uint32_t instance, void *buffer, uint32_t length);
    int32_t (*uniform)(uint32_t instance, int32_t minimum, int32_t maximum, int32_t *out);
} rep_random_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_random_service_v1_t) == 16 + 2 * sizeof(void *), "random v1 table");

#ifdef __cplusplus
}
#endif

#endif
