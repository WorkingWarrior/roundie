/* Freestanding memory functions for ABI 4 applications (EXPERIMENTAL).
 *
 * An ABI 4 ELF imports nothing (docs/device-services.md section 3.2), but the
 * compiler emits calls to memset, memcpy, memmove and memcmp for structure
 * initialisation, copies and comparisons even with -fno-builtin. rep4_add_app
 * links these hidden definitions into every application. They are built with
 * -fno-tree-loop-distribute-patterns so that the loops below are not turned
 * back into calls to themselves. */
#include <stddef.h>
#include <stdint.h>

#define REP4_RUNTIME_HIDDEN __attribute__((visibility("hidden")))

REP4_RUNTIME_HIDDEN void *memset(void *destination, int value, size_t length)
{
    uint8_t *bytes = destination;
    for (size_t index = 0; index < length; index++) {
        bytes[index] = (uint8_t)value;
    }
    return destination;
}

REP4_RUNTIME_HIDDEN void *memcpy(void *destination, const void *source, size_t length)
{
    uint8_t *to = destination;
    const uint8_t *from = source;
    for (size_t index = 0; index < length; index++) {
        to[index] = from[index];
    }
    return destination;
}

REP4_RUNTIME_HIDDEN void *memmove(void *destination, const void *source, size_t length)
{
    uint8_t *to = destination;
    const uint8_t *from = source;
    if (to < from) {
        for (size_t index = 0; index < length; index++) {
            to[index] = from[index];
        }
    } else {
        for (size_t index = length; index > 0; index--) {
            to[index - 1] = from[index - 1];
        }
    }
    return destination;
}

REP4_RUNTIME_HIDDEN int memcmp(const void *left, const void *right, size_t length)
{
    const uint8_t *a = left;
    const uint8_t *b = right;
    for (size_t index = 0; index < length; index++) {
        if (a[index] != b[index]) {
            return a[index] < b[index] ? -1 : 1;
        }
    }
    return 0;
}

/* The vtable slot of a pure virtual C++ function. Without a C++ runtime the
 * reference would be an import; a call, only possible on an object under
 * construction or already destroyed, traps. */
void __cxa_pure_virtual(void) __attribute__((visibility("hidden"), noreturn));
void __cxa_pure_virtual(void)
{
    __builtin_trap();
}
