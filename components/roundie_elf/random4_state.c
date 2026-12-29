#include "random4_state.h"

int32_t rep4_random_uniform(void (*source)(void *buffer, size_t length), int32_t minimum, int32_t maximum)
{
    /* 0 stands for the full 2^32 range. */
    uint32_t range = (uint32_t)maximum - (uint32_t)minimum + 1U;
    uint32_t rejected = range == 0 ? 0 : (0U - range) % range; /* 2^32 mod range */
    uint32_t value;
    do {
        source(&value, sizeof(value));
    } while (value < rejected);
    if (range != 0) {
        value %= range;
    }
    return (int32_t)((uint32_t)minimum + value);
}
