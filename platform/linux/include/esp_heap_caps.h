/* Desktop stand-in for the ESP-IDF capability allocator: every capability is
 * ordinary memory. */
#pragma once
#include <stddef.h>
#include <stdlib.h>

#define MALLOC_CAP_8BIT 1U
#define MALLOC_CAP_SPIRAM 2U

static inline void *heap_caps_malloc(size_t size, unsigned caps)
{
    (void)caps;
    return malloc(size);
}

static inline void *heap_caps_calloc(size_t count, size_t size, unsigned caps)
{
    (void)caps;
    return calloc(count, size);
}

static inline void *heap_caps_aligned_alloc(size_t alignment, size_t size, unsigned caps)
{
    (void)caps;
    /* C11 aligned_alloc takes a size that is a multiple of the alignment. */
    return aligned_alloc(alignment, (size + alignment - 1U) / alignment * alignment);
}

static inline void *heap_caps_aligned_calloc(size_t alignment, size_t count, size_t size, unsigned caps)
{
    void *memory = heap_caps_aligned_alloc(alignment, count * size, caps);
    if (memory != NULL) {
        unsigned char *bytes = memory;
        for (size_t i = 0; i < count * size; i++) {
            bytes[i] = 0;
        }
    }
    return memory;
}

static inline void heap_caps_free(void *memory)
{
    free(memory);
}
