/* Toolchain constructs an application must not bring: a libgcc helper left
 * unlinked, errno and thread-local storage. */
#include <stdint.h>
#include "rep/rep4.h"
#if REP_COMPAT_PROBE == 1
#include <errno.h>
#endif
REP4_MANIFEST(rep4_manifest, 0, REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0));
static volatile uint64_t numerator = UINT64_C(0x1234567890abcdef);
static volatile uint64_t denominator = 7;
static volatile uint64_t result;
#if REP_COMPAT_PROBE == 2
extern _Thread_local int probe_tls;
#endif
__attribute__((visibility("default"))) const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *core)
{
    (void)core;
#if REP_COMPAT_PROBE == 1
    result = (uint64_t)errno;
#elif REP_COMPAT_PROBE == 2
    result = (uint64_t)probe_tls;
#else
    result = numerator / denominator;
#endif
    return (const rep_descriptor_v4_t *)(uintptr_t)result;
}
