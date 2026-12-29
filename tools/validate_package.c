#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/sha.h>
#include "roundie_package_format.h"

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    FILE *file = fopen(argv[1], "rb");
    uint8_t *bytes = malloc(ROUNDIE_PACKAGE_MAX + 1);
    if (file == NULL || bytes == NULL) {
        if (file != NULL) {
            fclose(file);
        }
        free(bytes);
        return 2;
    }
    size_t size = fread(bytes, 1, ROUNDIE_PACKAGE_MAX + 1, file);
    bool okay = ferror(file) == 0;
    okay = fclose(file) == 0 && okay;
    roundie_package_metadata_t metadata;
    roundie_elf_info_t elf;
    char error[ROUNDIE_ELF_ERROR_SIZE] = "file-read";
    uint8_t digest[32];
    if (okay) {
        okay = roundie_package_decode(bytes, size, size, &metadata, error);
    }
    if (okay && !roundie_package_compatible(&metadata)) {
        snprintf(error, sizeof(error), "%s", roundie_package_refusal(&metadata));
        okay = false;
    }
    if (okay) {
        okay = SHA256(bytes + metadata.elf_offset, metadata.elf_size, digest) != NULL &&
            memcmp(digest, metadata.elf_digest, 32) == 0;
        if (!okay) {
            snprintf(error, sizeof(error), "package-ELF-digest");
        }
    }
    if (okay) {
        okay = roundie_elf_validate(bytes + metadata.elf_offset, metadata.elf_size, &elf, error);
        if (okay && elf.abi_version != metadata.abi) {
            snprintf(error, sizeof(error), "package-ELF-ABI");
            okay = false;
        }
        /* RPK2: the record must be the ELF's .rep.abi; whether a device meets
         * it is checked on the device at installation and launch. */
        if (okay && !roundie_package_requirements_match(&metadata, bytes + ROUNDIE_PACKAGE_PREFIX,
                                                        bytes + metadata.elf_offset, &elf)) {
            snprintf(error, sizeof(error), "package-requirements");
            okay = false;
        }
    }
    /* Resources: the table, every digest and every pixel index (the device
     * checks the table at installation and each resource when it loads). */
    uint16_t resources = 0;
    if (okay && metadata.resources_size != 0) {
        const uint8_t *section = bytes + metadata.resources_offset;
        okay = roundie_resources_header(section, metadata.resources_size, &resources);
        for (uint16_t i = 0; okay && i < resources; i++) {
            roundie_resource_entry_t entry;
            okay = roundie_resources_entry(section + ROUNDIE_RESOURCES_HEADER + i * ROUNDIE_RESOURCE_ENTRY,
                                           metadata.resources_size, resources, &entry) &&
                SHA256(section + entry.offset, entry.length, digest) != NULL &&
                memcmp(digest, entry.sha256, 32) == 0 && roundie_resource_data_valid(&entry, section + entry.offset);
        }
        if (!okay) {
            snprintf(error, sizeof(error), "package-resources");
        }
    }
    free(bytes);
    if (!okay) {
        fprintf(stderr, "Package rejected: %s\n", error);
        return 3;
    }
    printf("{\"format\":%u,\"size\":%zu,\"elf_size\":%u,\"abi\":%u,\"code\":%u,\"data\":%u,"
           "\"requirements_size\":%u,\"resources_size\":%u,\"resources\":%u}\n",
           metadata.format, size, metadata.elf_size, elf.abi_version, elf.code_bytes, elf.data_bytes,
           metadata.requirements_size, metadata.resources_size, resources);
    return 0;
}
