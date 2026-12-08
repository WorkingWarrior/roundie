#pragma once
/* ABI 4 struct extension rules (docs/device-services.md section 4.3, rule 4).
 * Every request, result and info struct starts with uint32_t struct_size.
 * Pure functions; the caller has already checked that the application's
 * pointer covers struct_size bytes it may access. */
#include <stdint.h>

/* First word of an application struct, read without alignment assumptions. */
uint32_t rep4_struct_size(const void *application);

/* Input: accepts any size not smaller than first_size, copies the prefix
 * firmware knows into `known` (known_size bytes, zero-filled beyond the
 * caller's size) and requires every byte beyond known_size to be zero.
 * REP_OK, REP_ERR_INVALID (NULL or too small) or REP_ERR_UNSUPPORTED
 * (non-zero tail). Reserved fields and flags are the caller's checks. */
int32_t rep4_struct_read(const void *application, uint32_t first_size, void *known, uint32_t known_size);

/* Output: the caller's struct_size is its buffer size, at least first_size.
 * Writes min(caller, known_size) bytes of `known`, zero-fills the rest of the
 * caller's struct and stores the number of bytes written in struct_size.
 * REP_OK or REP_ERR_INVALID. */
int32_t rep4_struct_write(void *application, uint32_t first_size, const void *known, uint32_t known_size);
