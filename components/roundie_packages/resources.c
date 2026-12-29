/* RPK2 resource section decoding (roundie_package_resources.h). */
#include <string.h>
#include "roundie_package_resources.h"

static uint16_t read16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t roundie_resource_row_bytes(uint8_t format, uint16_t width)
{
    if (format == ROUNDIE_RESOURCE_I4) {
        return ((uint32_t)width + 1U) / 2U;
    }
    return width;
}

bool roundie_resources_header(const uint8_t header[ROUNDIE_RESOURCES_HEADER], uint32_t section_length,
                              uint16_t *count)
{
    uint16_t entries = read16(header + 4);
    uint32_t table = read32(header + 8);
    if (memcmp(header, "RRS1", 4) != 0 || entries == 0 || entries > ROUNDIE_RESOURCES_COUNT_MAX ||
        read16(header + 6) != 0 || read32(header + 12) != 0 ||
        table != ROUNDIE_RESOURCES_HEADER + ROUNDIE_RESOURCE_ENTRY * (uint32_t)entries ||
        section_length > ROUNDIE_RESOURCES_MAX || table > section_length) {
        return false;
    }
    *count = entries;
    return true;
}

bool roundie_resources_entry(const uint8_t entry[ROUNDIE_RESOURCE_ENTRY], uint32_t section_length, uint16_t count,
                             roundie_resource_entry_t *out)
{
    memset(out, 0, sizeof(*out));
    out->format = entry[0];
    out->palette_count = read16(entry + 2);
    out->width = read16(entry + 4);
    out->height = read16(entry + 6);
    out->offset = read32(entry + 8);
    out->length = read32(entry + 12);
    memcpy(out->sha256, entry + 16, 32);
    uint16_t palette_max = 0;
    if (out->format == ROUNDIE_RESOURCE_I4) {
        palette_max = 16;
    } else if (out->format == ROUNDIE_RESOURCE_I8) {
        palette_max = 256;
    }
    if (palette_max == 0 || entry[1] != 0 || out->palette_count == 0 || out->palette_count > palette_max ||
        out->width == 0 || out->height == 0) {
        return false;
    }
    uint64_t expected = (uint64_t)out->palette_count * ROUNDIE_RESOURCE_PALETTE_ENTRY +
        (uint64_t)roundie_resource_row_bytes(out->format, out->width) * out->height;
    uint32_t table = ROUNDIE_RESOURCES_HEADER + ROUNDIE_RESOURCE_ENTRY * (uint32_t)count;
    return out->length == expected && out->offset >= table && out->offset <= section_length &&
        section_length - out->offset >= out->length;
}

bool roundie_resource_data_valid(const roundie_resource_entry_t *entry, const uint8_t *data)
{
    for (uint32_t i = 0; i < entry->palette_count; i++) {
        if (data[i * ROUNDIE_RESOURCE_PALETTE_ENTRY + 3U] != 0) {
            return false;
        }
    }
    const uint8_t *pixels = data + (uint32_t)entry->palette_count * ROUNDIE_RESOURCE_PALETTE_ENTRY;
    uint32_t row_bytes = roundie_resource_row_bytes(entry->format, entry->width);
    for (uint32_t y = 0; y < entry->height; y++) {
        const uint8_t *row = pixels + y * row_bytes;
        for (uint32_t x = 0; x < entry->width; x++) {
            uint32_t index = 0;
            if (entry->format == ROUNDIE_RESOURCE_I4) {
                index = (x % 2U) == 0 ? (uint32_t)(row[x / 2U] >> 4) : (uint32_t)(row[x / 2U] & 0x0FU);
            } else {
                index = row[x];
            }
            if (index >= entry->palette_count) {
                return false;
            }
        }
        /* An odd I4 row's last low nibble is padding: zero. */
        if (entry->format == ROUNDIE_RESOURCE_I4 && (entry->width % 2U) != 0 && (row[row_bytes - 1U] & 0x0FU) != 0) {
            return false;
        }
    }
    return true;
}
