#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "roundie_elf_validate.h"

#define ROUNDIE_PACKAGE_HEADER 64U
#define ROUNDIE_PACKAGE_MANIFEST 160U
#define ROUNDIE_PACKAGE_PREFIX (ROUNDIE_PACKAGE_HEADER + ROUNDIE_PACKAGE_MANIFEST)
/* RPK2 (ABI 4) adds a copy of the ELF's .rep.abi record after the manifest:
 * a 32-byte header and 1..32 16-byte service declarations (docs/package-format.md). */
#define ROUNDIE_PACKAGE_REQUIREMENTS_MIN (32U + 16U)
#define ROUNDIE_PACKAGE_REQUIREMENTS_MAX (32U + 16U * 32U)
/* RPK2 may end with a resource section of S bytes (envelope offset 56;
 * roundie_package_resources.h): 0, or 64..ROUNDIE_RESOURCES_MAX. */
#include "roundie_package_resources.h"
#define ROUNDIE_PACKAGE_MAX \
    (ROUNDIE_PACKAGE_PREFIX + ROUNDIE_PACKAGE_REQUIREMENTS_MAX + ROUNDIE_ELF_MAX_FILE + ROUNDIE_RESOURCES_MAX)
#define ROUNDIE_PACKAGE_ID 64U
#define ROUNDIE_PACKAGE_NAME 64U
/* Each build accepts only packages of its own target (docs/native-apps.md, N3). */
#if ROUNDIE_TARGET_LINUX_X64
#define ROUNDIE_PACKAGE_TARGET "linux-x64.rep1"
#else
#define ROUNDIE_PACKAGE_TARGET "esp32s3.rep1"
#endif
#define ROUNDIE_PACKAGE_API 1U

typedef struct {
    uint16_t format; /* 1: RPK1, ABI 1-3; 2: RPK2, ABI 4 */
    char id[ROUNDIE_PACKAGE_ID];
    char name[ROUNDIE_PACKAGE_NAME];
    uint16_t version[3];
    uint16_t abi;
    char target[16];
    uint16_t api;
    uint32_t elf_size;
    uint32_t requirements_size; /* RPK2: bytes of the .rep.abi copy; RPK1: 0 */
    uint32_t elf_offset;        /* ROUNDIE_PACKAGE_PREFIX + requirements_size */
    uint32_t resources_size;    /* RPK2: bytes of the resource section, 0 for none */
    uint32_t resources_offset;  /* elf_offset + elf_size */
    uint8_t elf_digest[32];
} roundie_package_metadata_t;

bool roundie_package_id_valid(const char *id);
/* Decode serialized bytes, never a native struct cast. Structural validation
 * accepts future ABI/target values so discovery can report INCOMPATIBLE. */
bool roundie_package_decode(const void *prefix, size_t available, size_t total,
                            roundie_package_metadata_t *out,
                            char error[ROUNDIE_ELF_ERROR_SIZE]);
bool roundie_package_compatible(const roundie_package_metadata_t *metadata);
/* The error of a package roundie_package_compatible() refused. */
const char *roundie_package_refusal(const roundie_package_metadata_t *metadata);
/* RPK2: the requirements record is the validated ELF's .rep.abi section byte
 * for byte, so the package and the ELF cannot disagree. RPK1: the ELF has no
 * such section. */
bool roundie_package_requirements_match(const roundie_package_metadata_t *metadata, const uint8_t *record,
                                        const uint8_t *elf, const roundie_elf_info_t *info);
int roundie_package_version_compare(const uint16_t left[3], const uint16_t right[3]);
