/* Pure part of the ABI 4 random service: host testable. */
#ifndef ROUNDIE_ELF_RANDOM4_STATE_H
#define ROUNDIE_ELF_RANDOM4_STATE_H

#include <stddef.h>
#include <stdint.h>

/* A value in [minimum, maximum] (minimum <= maximum) from `source`, without
 * modulo bias: draws below 2^32 mod range are drawn again. */
int32_t rep4_random_uniform(void (*source)(void *buffer, size_t length), int32_t minimum, int32_t maximum);

#endif
