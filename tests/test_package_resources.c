/* RPK2 resources: the decoder and the package-side reader of resource_load
 * (resources.c, resource_read.c) on real packages built by
 * tools/roundie_package.py. argv: a package with resources 0 (I4 3x2) and 1
 * (I8 2x2); the same package with one pixel byte of resource 1 flipped. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rep/rep4_draw.h"
#include "roundie_elf_draw.h"
#include "roundie_packages.h"

static int allocations;

static void *allocate(size_t size)
{
    allocations++;
    return malloc(size);
}

static void release(void *data)
{
    if (data != NULL) {
        allocations--;
    }
    free(data);
}

static roundie_package_metadata_t metadata_of(const char *path)
{
    FILE *file = fopen(path, "rb");
    assert(file != NULL);
    static uint8_t bytes[ROUNDIE_PACKAGE_MAX + 1];
    size_t size = fread(bytes, 1, sizeof(bytes), file);
    assert(fclose(file) == 0);
    roundie_package_metadata_t metadata;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_package_decode(bytes, size, size, &metadata, error));
    assert(metadata.format == 2 && metadata.resources_size != 0);
    assert(metadata.resources_offset + metadata.resources_size == size);
    /* The envelope's resource length is part of the exact total. */
    bytes[56] ^= 1U;
    assert(!roundie_package_decode(bytes, size, size, &metadata, error));
    bytes[56] ^= 1U;
    bytes[60] = 1U; /* still reserved */
    assert(!roundie_package_decode(bytes, size, size, &metadata, error));
    bytes[60] = 0U;
    assert(roundie_package_decode(bytes, size, size, &metadata, error));
    return metadata;
}

static void test_decoder(void)
{
    uint8_t header[ROUNDIE_RESOURCES_HEADER] = {'R', 'R', 'S', '1', 1, 0, 0, 0, 64, 0, 0, 0, 0, 0, 0, 0};
    uint16_t count = 0;
    assert(roundie_resources_header(header, 64 + 8, &count) && count == 1);
    assert(!roundie_resources_header(header, 63, &count));        /* table outside the section */
    header[4] = 2;
    assert(!roundie_resources_header(header, 200, &count));       /* table length mismatch */
    header[4] = 1;
    header[12] = 1;
    assert(!roundie_resources_header(header, 200, &count));       /* reserved */
    header[12] = 0;
    /* I4 3x1, two colours: 8 bytes palette + 2 bytes row at 64. */
    uint8_t entry[ROUNDIE_RESOURCE_ENTRY] = {ROUNDIE_RESOURCE_I4, 0, 2, 0, 3, 0, 1, 0, 64, 0, 0, 0, 10, 0, 0, 0};
    roundie_resource_entry_t decoded;
    assert(roundie_resources_entry(entry, 74, 1, &decoded) && decoded.width == 3 && decoded.length == 10);
    assert(!roundie_resources_entry(entry, 73, 1, &decoded));     /* past the section */
    entry[12] = 11;
    assert(!roundie_resources_entry(entry, 80, 1, &decoded));     /* length != palette + rows */
    entry[12] = 10;
    entry[2] = 17;
    assert(!roundie_resources_entry(entry, 80, 1, &decoded));     /* I4 palette > 16 */
    entry[2] = 2;
    entry[0] = 3;
    assert(!roundie_resources_entry(entry, 80, 1, &decoded));     /* unknown format */
    entry[0] = ROUNDIE_RESOURCE_I4;
    entry[8] = 16;
    assert(!roundie_resources_entry(entry, 80, 1, &decoded));     /* inside the table */
    entry[8] = 64;
    assert(roundie_resources_entry(entry, 74, 1, &decoded));
    uint8_t data[10] = {0x1F, 0, 255, 0, 0xE0, 0x07, 128, 0, 0x01, 0x10};
    assert(roundie_resource_data_valid(&decoded, data));
    data[9] = 0x11;                                               /* odd row padding not zero */
    assert(!roundie_resource_data_valid(&decoded, data));
    data[9] = 0x20;                                               /* index 2 of 2 colours */
    assert(!roundie_resource_data_valid(&decoded, data));
    data[9] = 0x10;
    data[3] = 1;                                                  /* palette padding */
    assert(!roundie_resource_data_valid(&decoded, data));
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    test_decoder();
    roundie_package_metadata_t metadata = metadata_of(argv[1]);
    roundie_elf_resource_t resource;
    assert(roundie_packages_resource_read(argv[1], metadata.resources_offset, metadata.resources_size, 0, allocate,
                                          release, &resource) == REP_OK);
    assert(resource.format == REP_DRAW_RESOURCE_I4 && resource.width == 3 && resource.height == 2 &&
           resource.palette_count == 3 && resource.length == 3 * 4 + 2 * 2);
    /* Palette 0: red (0xF800), alpha 255; pixels row 0: 0 1 2. */
    assert(resource.data[0] == 0x00 && resource.data[1] == 0xF8 && resource.data[2] == 255);
    assert(resource.data[12] == 0x01 && resource.data[13] == 0x20);
    release(resource.data);
    assert(roundie_packages_resource_read(argv[1], metadata.resources_offset, metadata.resources_size, 1, allocate,
                                          release, &resource) == REP_OK);
    assert(resource.format == REP_DRAW_RESOURCE_I8 && resource.width == 2 && resource.height == 2 &&
           resource.length == 2 * 4 + 4);
    release(resource.data);
    /* No such index; a missing file; a flipped pixel byte: refused, nothing kept. */
    assert(roundie_packages_resource_read(argv[1], metadata.resources_offset, metadata.resources_size, 2, allocate,
                                          release, &resource) == REP_ERR_INVALID);
    assert(roundie_packages_resource_read("/nonexistent/x.rpk", metadata.resources_offset, metadata.resources_size,
                                          0, allocate, release, &resource) == REP_ERR_IO);
    assert(roundie_packages_resource_read(argv[2], metadata.resources_offset, metadata.resources_size, 1, allocate,
                                          release, &resource) == REP_ERR_IO);
    assert(resource.data == NULL);
    assert(roundie_packages_resource_read(argv[2], metadata.resources_offset, metadata.resources_size, 0, allocate,
                                          release, &resource) == REP_OK);
    release(resource.data);
    assert(allocations == 0);
    puts("package resources: ok");
    return 0;
}
