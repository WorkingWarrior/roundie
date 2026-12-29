/* resource_load's reader (roundie_elf_draw.h): one resource of an installed
 * RPK2 package, read through the bounded VFS calls, its SHA-256 and its
 * pixel indices checked before the draw service sees it. */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include "psa/crypto.h"
#include "rep/rep4_draw.h"
#include "roundie_bounded_io.h"
#include "roundie_elf_draw.h"
#include "roundie_package_resources.h"
#include "roundie_packages.h"

_Static_assert(REP_DRAW_RESOURCE_I4 == ROUNDIE_RESOURCE_I4 && REP_DRAW_RESOURCE_I8 == ROUNDIE_RESOURCE_I8,
               "resource formats");

int32_t roundie_packages_resource_read(const char *path, uint32_t offset, uint32_t length, uint32_t index,
                                       void *(*allocate)(size_t size), void (*release)(void *data),
                                       roundie_elf_resource_t *out)
{
    memset(out, 0, sizeof(*out));
    if (path == NULL || length == 0) {
        return REP_ERR_INVALID;
    }
    int file = roundie_io_open(path, O_RDONLY, 0);
    if (file < 0) {
        return REP_ERR_IO;
    }
    int32_t result = REP_ERR_IO;
    uint8_t header[ROUNDIE_RESOURCES_HEADER];
    uint8_t bytes[ROUNDIE_RESOURCE_ENTRY];
    uint16_t count = 0;
    roundie_resource_entry_t entry;
    uint8_t *data = NULL;
    if (roundie_io_lseek(file, (off_t)offset, SEEK_SET) != (off_t)offset ||
        !roundie_io_read_exact(file, header, sizeof(header))) {
        goto done;
    }
    result = REP_ERR_INVALID;
    if (!roundie_resources_header(header, length, &count) || index >= count) {
        goto done;
    }
    off_t at = (off_t)offset + ROUNDIE_RESOURCES_HEADER + (off_t)index * ROUNDIE_RESOURCE_ENTRY;
    if (roundie_io_lseek(file, at, SEEK_SET) != at || !roundie_io_read_exact(file, bytes, sizeof(bytes))) {
        result = REP_ERR_IO;
        goto done;
    }
    if (!roundie_resources_entry(bytes, length, count, &entry)) {
        goto done;
    }
    data = allocate(entry.length);
    if (data == NULL) {
        result = REP_ERR_NO_MEMORY;
        goto done;
    }
    at = (off_t)offset + (off_t)entry.offset;
    uint8_t digest[32];
    size_t digest_length = 0;
    if (roundie_io_lseek(file, at, SEEK_SET) != at || !roundie_io_read_exact(file, data, entry.length) ||
        psa_hash_compute(PSA_ALG_SHA_256, data, entry.length, digest, sizeof(digest), &digest_length) !=
            PSA_SUCCESS ||
        digest_length != sizeof(digest) || memcmp(digest, entry.sha256, sizeof(digest)) != 0) {
        result = REP_ERR_IO;
        goto done;
    }
    if (!roundie_resource_data_valid(&entry, data)) {
        goto done;
    }
    out->format = entry.format;
    out->palette_count = entry.palette_count;
    out->width = entry.width;
    out->height = entry.height;
    out->length = entry.length;
    out->data = data;
    data = NULL;
    result = REP_OK;
done:
    if (data != NULL) {
        release(data);
    }
    if (roundie_io_close(file) != 0 && result == REP_OK) {
        release(out->data);
        memset(out, 0, sizeof(*out));
        result = REP_ERR_IO;
    }
    return result;
}
