#pragma once
/* RPK2 resource section (docs/package-format.md, "Resources"): palette images
 * outside the ELF, loaded by the draw service's resource_load (docs/
 * device-services.md section 12.5). Bytes are decoded bytewise, little
 * endian, never by a native struct cast. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ROUNDIE_RESOURCES_HEADER 16U
#define ROUNDIE_RESOURCE_ENTRY 48U
#define ROUNDIE_RESOURCES_COUNT_MAX 64U
#define ROUNDIE_RESOURCES_MAX (192U * 1024U) /* the whole section */
#define ROUNDIE_RESOURCE_I4 1U
#define ROUNDIE_RESOURCE_I8 2U
#define ROUNDIE_RESOURCE_PALETTE_ENTRY 4U /* RGB565 (u16), alpha (u8), zero */

typedef struct {
    uint8_t format;          /* ROUNDIE_RESOURCE_I4 or _I8 */
    uint16_t palette_count;  /* 1..16 (I4) or 1..256 (I8) */
    uint16_t width;
    uint16_t height;
    uint32_t offset;         /* from the section start */
    uint32_t length;         /* palette and pixels */
    uint8_t sha256[32];      /* of those `length` bytes */
} roundie_resource_entry_t;

/* Bytes of one pixel row: I4 packs two pixels a byte, the first in the high
 * nibble; rows start on a byte. */
uint32_t roundie_resource_row_bytes(uint8_t format, uint16_t width);
/* The section header: magic "RRS1", count 1..ROUNDIE_RESOURCES_COUNT_MAX,
 * table length 16 + 48 * count within `section_length`, reserved zero. */
bool roundie_resources_header(const uint8_t header[ROUNDIE_RESOURCES_HEADER], uint32_t section_length,
                              uint16_t *count);
/* One table entry: a known format, its palette count, a nonzero size, the
 * length palette + rows, and its bytes after the table, inside the section. */
bool roundie_resources_entry(const uint8_t entry[ROUNDIE_RESOURCE_ENTRY], uint32_t section_length, uint16_t count,
                             roundie_resource_entry_t *out);
/* After the digest: zero palette padding and every pixel index below the
 * palette count. `data` holds the entry's `length` bytes. */
bool roundie_resource_data_valid(const roundie_resource_entry_t *entry, const uint8_t *data);
