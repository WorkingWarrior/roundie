/* System side of the ABI 4 random service (random4.c). */
#ifndef ROUNDIE_ELF_RANDOM_H
#define ROUNDIE_ELF_RANDOM_H

#include <stddef.h>

/* The platform's random source. It may be called from the executor only. */
typedef void (*roundie_elf_random_source_t)(void *buffer, size_t length);

/* Once, before the runtime starts: registers the service with `source`. */
void roundie_elf_random4_configure(roundie_elf_random_source_t source);

#endif
