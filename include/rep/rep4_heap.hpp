/* C++ new and delete for ABI 4 applications (EXPERIMENTAL), on the core
 * alloc() and release() of the instance, so within its heap quota.
 * sdk/src/rep4_new.cpp defines the operators; rep4_add_app links it into
 * every application with C++ sources. docs/device-services.md section 4.4. */
#ifndef REP4_HEAP_HPP
#define REP4_HEAP_HPP

#include <new>

#include "rep/rep4.h"

namespace rep4 {

/* Call first in init(), or in start() when there is no init(), before any new:
 *     rep4::heap_bind(core, context->instance);
 *
 * When memory cannot be had (quota, system memory, a stopping instance, or no
 * bind), new (std::nothrow) returns nullptr and plain new traps: without
 * exceptions it has no way to report, and it never returns a null pointer.
 * delete of a pointer that new did not return, or twice, traps as well. */
__attribute__((visibility("hidden")))
void heap_bind(const rep_core_v1_t *core, uint32_t instance) noexcept;

} // namespace rep4

#endif
