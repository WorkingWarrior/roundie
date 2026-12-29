#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "roundie_elf_validate.h"

/* ABI 4 manifest (the .rep.abi section, docs/device-services.md section 3.5),
 * parsed from the ELF bytes into a fixed record. */
typedef struct {
    uint32_t permissions;
    uint32_t count;
    rep4_service_decl_t services[REP4_MANIFEST_MAX_SERVICES];
} roundie_elf_manifest_t;

/* Structure only: magic, ABI, size, count, order, known bits, zero reserved
 * fields, a required core declaration. Whether the device meets each
 * requirement is checked at launch. Input may be unaligned. */
bool roundie_elf_manifest_parse(const void *bytes, size_t size, roundie_elf_manifest_t *out,
                                char error[ROUNDIE_ELF_ERROR_SIZE]);
