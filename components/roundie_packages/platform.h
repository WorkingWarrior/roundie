#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* Fixed integration seams for IDF memory/admission/capacity. Host tests replace
 * these functions, while using the production VFS transaction and validator. */
bool roundie_packages_allowed(void);
bool roundie_packages_runtime_busy(void);
bool roundie_packages_capacity(size_t *free_bytes);
int64_t roundie_packages_clock(void);
void *roundie_packages_allocate(size_t size);
void roundie_packages_free(void *memory);
/* elf_digest: the verified SHA-256 of bytes (package elf_digest). */
int roundie_packages_execute(const char *id, uint8_t *bytes, size_t size, uint16_t abi,
                             const uint8_t elf_digest[32]);
/* An image blocked after an application fault (id and ELF digest) is not
 * launched; another image of the package is not blocked. Installing a new
 * version, removing the package or an explicit request clears the block
 * (docs/safe-mode.md, "Application faults"). unblock is false when the block
 * could not be cleared. */
bool roundie_packages_blocked(const char *id, const uint8_t elf_digest[32]);
bool roundie_packages_unblock(const char *id);
