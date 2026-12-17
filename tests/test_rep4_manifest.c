/* ABI 4 manifest parser and ABI dispatch table (components/roundie_elf/validate.c,
 * docs/device-services.md sections 3.2, 3.5 and 3.8). Host unit test, run
 * under ASan/UBSan by test_abi4_loader.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "roundie_elf_validate.h"
#include "roundie_elf_manifest.h"

typedef struct {
    rep4_manifest_header_t header;
    rep4_service_decl_t services[REP4_MANIFEST_MAX_SERVICES + 1];
} manifest_buffer_t;

static manifest_buffer_t valid(void)
{
    manifest_buffer_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    manifest.header.magic = REP4_MANIFEST_MAGIC;
    manifest.header.abi = REP4_ABI;
    manifest.header.permissions = REP_PERMISSION_MIC;
    manifest.header.count = 3;
    manifest.header.struct_size = sizeof(rep4_manifest_header_t) + 3 * sizeof(rep4_service_decl_t);
    manifest.services[0] = (rep4_service_decl_t){REP_SVC_CORE, 1, 1, 0, REP4_DECL_REQUIRED, {0, 0}};
    manifest.services[1] = (rep4_service_decl_t){REP_SVC_AUDIO_OUT, 1, 3, 2, REP4_DECL_REQUIRED, {0x5, 0}};
    manifest.services[2] = (rep4_service_decl_t){REP_SVC_AUDIO_IN, 1, 1, 0, 0, {0, 0}};
    return manifest;
}

static size_t size_of(const manifest_buffer_t *manifest)
{
    return manifest->header.struct_size;
}

/* Parses at an odd offset too: the section is not aligned in the file. */
static const char *parse(const manifest_buffer_t *manifest, size_t size)
{
    static char error[ROUNDIE_ELF_ERROR_SIZE];
    roundie_elf_manifest_t parsed;
    unsigned char *unaligned = malloc(size + 1);
    assert(unaligned != NULL);
    memcpy(unaligned + 1, manifest, size);
    bool okay = roundie_elf_manifest_parse(unaligned + 1, size, &parsed, error);
    char aligned_error[ROUNDIE_ELF_ERROR_SIZE];
    roundie_elf_manifest_t aligned;
    bool aligned_okay = roundie_elf_manifest_parse(manifest, size, &aligned, aligned_error);
    free(unaligned);
    assert(okay == aligned_okay);
    if (!okay) {
        assert(strcmp(error, aligned_error) == 0);
        return error;
    }
    assert(memcmp(&parsed, &aligned, sizeof(parsed)) == 0);
    return "OK";
}

static void expect(const char *name, const manifest_buffer_t *manifest, size_t size, const char *expected)
{
    const char *actual = parse(manifest, size);
    if (strcmp(actual, expected) != 0) {
        fprintf(stderr, "%s: got %s, expected %s\n", name, actual, expected);
        abort();
    }
}

static void test_manifest(void)
{
    manifest_buffer_t manifest = valid();
    expect("valid", &manifest, size_of(&manifest), "OK");

    roundie_elf_manifest_t parsed;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_manifest_parse(&manifest, size_of(&manifest), &parsed, error));
    assert(parsed.count == 3 && parsed.permissions == REP_PERMISSION_MIC);
    assert(parsed.services[1].service == REP_SVC_AUDIO_OUT && parsed.services[1].min_minor == 2 &&
           parsed.services[1].major_min == 1 && parsed.services[1].major_max == 3 &&
           parsed.services[1].features[0] == 0x5);
    assert(parsed.services[2].flags == 0);

    expect("null", &manifest, 0, "manifest-size");
    expect("truncated-header", &manifest, sizeof(rep4_manifest_header_t) - 1, "manifest-size");
    expect("section-shorter", &manifest, size_of(&manifest) - 4, "manifest-size");
    expect("section-longer", &manifest, size_of(&manifest) + 4, "manifest-size");

    manifest = valid();
    manifest.header.magic ^= 1;
    expect("magic", &manifest, size_of(&manifest), "manifest-version");
    manifest = valid();
    manifest.header.abi = 3;
    expect("abi-3", &manifest, size_of(&manifest), "manifest-version");
    manifest = valid();
    manifest.header.abi = 5;
    expect("abi-5", &manifest, size_of(&manifest), "manifest-version");

    manifest = valid();
    manifest.header.count = 0;
    manifest.header.struct_size = sizeof(rep4_manifest_header_t);
    expect("count-0", &manifest, sizeof(rep4_manifest_header_t), "manifest-count");
    manifest = valid();
    manifest.header.count = REP4_MANIFEST_MAX_SERVICES + 1;
    manifest.header.struct_size = (uint32_t)(sizeof(rep4_manifest_header_t) +
                                             manifest.header.count * sizeof(rep4_service_decl_t));
    expect("count-33", &manifest, sizeof(manifest), "manifest-count");
    manifest = valid();
    manifest.header.count = UINT32_MAX;
    expect("count-overflow", &manifest, size_of(&manifest), "manifest-count");
    manifest = valid();
    manifest.header.struct_size += 16;
    expect("struct-size", &manifest, size_of(&manifest), "manifest-size");

    manifest = valid();
    manifest.header.permissions = REP_PERMISSION_KNOWN + 1;
    expect("unknown-permission", &manifest, size_of(&manifest), "manifest-permissions");
    for (int i = 0; i < 3; i++) {
        manifest = valid();
        manifest.header.reserved[i] = 1;
        expect("reserved", &manifest, size_of(&manifest), "manifest-reserved");
    }

    manifest = valid();
    manifest.services[2].service = 0;
    expect("service-0", &manifest, size_of(&manifest), "manifest-declaration");
    manifest = valid();
    manifest.services[1].major_min = 0;
    expect("major-0", &manifest, size_of(&manifest), "manifest-declaration");
    manifest = valid();
    manifest.services[1].major_max = 0;
    expect("major-max-0", &manifest, size_of(&manifest), "manifest-declaration");
    /* An empty range (max below min) is refused; a one-major range is fine. */
    manifest = valid();
    manifest.services[1].major_min = 4;
    expect("range-empty", &manifest, size_of(&manifest), "manifest-declaration");
    manifest = valid();
    manifest.services[1].major_min = 3;
    expect("range-one", &manifest, size_of(&manifest), "OK");
    manifest = valid();
    manifest.services[1].flags = 0x2;
    expect("unknown-flag", &manifest, size_of(&manifest), "manifest-declaration-flags");
    manifest = valid();
    manifest.services[2].features[1] = 1;
    expect("use-with-features", &manifest, size_of(&manifest), "manifest-use-features");
    manifest = valid();
    manifest.services[2].service = REP_SVC_AUDIO_OUT;
    expect("duplicate", &manifest, size_of(&manifest), "manifest-order");
    manifest = valid();
    manifest.services[1].service = REP_SVC_MEDIA;
    expect("unsorted", &manifest, size_of(&manifest), "manifest-order");

    manifest = valid();
    manifest.services[0].flags = 0;
    expect("core-optional", &manifest, size_of(&manifest), "manifest-core-required");
    manifest = valid();
    manifest.services[0] = manifest.services[1];
    manifest.services[1] = manifest.services[2];
    manifest.header.count = 2;
    manifest.header.struct_size -= sizeof(rep4_service_decl_t);
    expect("core-missing", &manifest, size_of(&manifest), "manifest-core-required");

    /* A service unknown to this firmware is declared fine; launch decides. */
    manifest = valid();
    manifest.services[2].service = 0x7FFF;
    expect("unknown-service", &manifest, size_of(&manifest), "OK");

    /* Full manifest at the limit. */
    manifest = valid();
    manifest.header.count = REP4_MANIFEST_MAX_SERVICES;
    manifest.header.struct_size = (uint32_t)(sizeof(rep4_manifest_header_t) +
                                             REP4_MANIFEST_MAX_SERVICES * sizeof(rep4_service_decl_t));
    for (uint16_t i = 0; i < REP4_MANIFEST_MAX_SERVICES; i++) {
        manifest.services[i] = (rep4_service_decl_t){(uint16_t)(i + 1), 1, 1, 0, 0, {0, 0}};
    }
    manifest.services[0].flags = REP4_DECL_REQUIRED;
    expect("count-32", &manifest, size_of(&manifest), "OK");

    /* Parse failure leaves no partial result behind. */
    manifest = valid();
    manifest.services[2].service = REP_SVC_CORE;
    memset(&parsed, 0xA5, sizeof(parsed));
    assert(!roundie_elf_manifest_parse(&manifest, size_of(&manifest), &parsed, error));
    assert(parsed.count == 0 && parsed.permissions == 0);
}

/* Every single-byte change of a valid manifest either parses to the same
 * structural rules or is refused; none crashes or reads out of bounds. */
static void test_mutations(void)
{
    manifest_buffer_t base = valid();
    size_t size = size_of(&base);
    for (size_t offset = 0; offset < size; offset++) {
        for (unsigned bit = 0; bit < 8; bit++) {
            manifest_buffer_t mutated = base;
            ((unsigned char *)&mutated)[offset] ^= (unsigned char)(1U << bit);
            roundie_elf_manifest_t parsed;
            char error[ROUNDIE_ELF_ERROR_SIZE];
            if (roundie_elf_manifest_parse(&mutated, size, &parsed, error)) {
                assert(parsed.count >= 1 && parsed.count <= REP4_MANIFEST_MAX_SERVICES);
                assert(parsed.services[0].service == REP_SVC_CORE);
                assert((parsed.permissions & ~REP_PERMISSION_KNOWN) == 0);
            } else {
                assert(strncmp(error, "manifest-", 9) == 0);
            }
        }
    }
}

static void test_abi_table(void)
{
    assert(roundie_elf_abi(0) == NULL);
    assert(roundie_elf_abi(5) == NULL);
    assert(roundie_elf_abi(UINT32_MAX) == NULL);
    const char *const entries[] = {"rep_app_entry", "rep_app_entry_v2", "rep_app_entry_v3", "rep_app_entry_v4"};
    for (uint32_t abi = 1; abi <= 4; abi++) {
        const roundie_elf_abi_t *row = roundie_elf_abi(abi);
        assert(row != NULL && row->abi == abi && strcmp(row->entry_symbol, entries[abi - 1]) == 0);
    }
    assert(roundie_elf_abi(4)->imports == NULL);

    /* v1-v3 rows unchanged (section 3.8). */
    assert(roundie_elf_import_matches("rep_abi_v1", 1));
    assert(!roundie_elf_import_matches("rep_abi_v2", 1));
    assert(roundie_elf_import_matches("rep_abi_v2", 2));
    assert(!roundie_elf_import_matches("rep_abi_v3", 2));
    assert(roundie_elf_import_matches("rep_abi_v3", 3));
    assert(roundie_elf_import_matches("rep_storage_v1", 3));
    assert(roundie_elf_import_matches("rep_audio_v1", 3));
    assert(!roundie_elf_import_matches("rep_abi_v1", 3));
    /* ABI 4 binds nothing, not even the older tables. */
    const char *const names[] = {"rep_abi_v1", "rep_abi_v2", "rep_abi_v3", "rep_storage_v1",
                                 "rep_audio_v1", "rep_app_entry_v4", "__udivdi3", ""};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        assert(!roundie_elf_import_matches(names[i], 4));
        assert(!roundie_elf_import_matches(names[i], 5));
    }
    assert(!roundie_elf_import_matches(NULL, 3));
    assert(roundie_elf_import_allowed("rep_abi_v1") && roundie_elf_import_allowed("rep_audio_v1"));
    assert(!roundie_elf_import_allowed("esp_restart") && !roundie_elf_import_allowed(NULL));
}

int main(void)
{
    test_manifest();
    test_mutations();
    test_abi_table();
    puts("rep4 manifest and ABI table: OK");
    return 0;
}
