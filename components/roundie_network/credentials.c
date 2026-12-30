#include "roundie_network_credentials.h"

#include <string.h>

#define BLOB_VERSION 1u

static const uint8_t magic[4] = {'R', 'N', 'E', 'T'};

static uint32_t crc32(const uint8_t *bytes, size_t length)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; i++) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8u; bit++) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static bool valid(const char *ssid, size_t ssid_length, const char *password, size_t password_length)
{
    if (ssid_length == 0u || ssid_length > ROUNDIE_NETWORK_SSID_MAX || memchr(ssid, '\0', ssid_length) != NULL) {
        return false;
    }
    if (password_length == 0u) {
        return true;
    }
    if (password_length < 8u || password_length > ROUNDIE_NETWORK_PASSWORD_MAX ||
        memchr(password, '\0', password_length) != NULL) {
        return false;
    }
    if (password_length == ROUNDIE_NETWORK_PASSWORD_MAX) {
        for (size_t i = 0; i < password_length; i++) {
            if (strchr("0123456789abcdefABCDEF", password[i]) == NULL) {
                return false;
            }
        }
    }
    return true;
}

static int find(const roundie_network_store_t *store, const char *ssid, size_t ssid_length)
{
    for (int i = 0; i < store->count; i++) {
        if (store->entries[i].ssid_length == ssid_length &&
            memcmp(store->entries[i].ssid, ssid, ssid_length) == 0) {
            return i;
        }
    }
    return -1;
}

roundie_network_store_result_t roundie_network_store_add(roundie_network_store_t *store, const char *ssid,
                                                        size_t ssid_length, const char *password,
                                                        size_t password_length)
{
    if (!valid(ssid, ssid_length, password, password_length)) {
        return ROUNDIE_NETWORK_STORE_INVALID;
    }
    int at = find(store, ssid, ssid_length);
    if (at < 0) {
        if (store->count >= ROUNDIE_NETWORK_MAX) {
            return ROUNDIE_NETWORK_STORE_FULL;
        }
        at = store->count++;
    }
    roundie_network_entry_t *entry = &store->entries[at];
    memset(entry, 0, sizeof(*entry));
    entry->ssid_length = (uint8_t)ssid_length;
    entry->password_length = (uint8_t)password_length;
    memcpy(entry->ssid, ssid, ssid_length);
    memcpy(entry->password, password, password_length);
    return ROUNDIE_NETWORK_STORE_OK;
}

roundie_network_store_result_t roundie_network_store_remove(roundie_network_store_t *store, const char *ssid,
                                                           size_t ssid_length)
{
    int at = find(store, ssid, ssid_length);
    if (at < 0) {
        return ROUNDIE_NETWORK_STORE_NOT_FOUND;
    }
    memmove(&store->entries[at], &store->entries[at + 1],
            (size_t)(store->count - at - 1) * sizeof(store->entries[0]));
    store->count--;
    memset(&store->entries[store->count], 0, sizeof(store->entries[0]));
    return ROUNDIE_NETWORK_STORE_OK;
}

void roundie_network_store_encode(const roundie_network_store_t *store, uint8_t blob[ROUNDIE_NETWORK_BLOB_SIZE])
{
    memcpy(blob, magic, sizeof(magic));
    blob[4] = BLOB_VERSION;
    blob[5] = store->count;
    memcpy(&blob[6], store->entries, sizeof(store->entries));
    const uint32_t crc = crc32(blob, ROUNDIE_NETWORK_BLOB_SIZE - 4u);
    for (unsigned i = 0; i < 4u; i++) {
        blob[ROUNDIE_NETWORK_BLOB_SIZE - 4u + i] = (uint8_t)(crc >> (8u * i));
    }
}

bool roundie_network_store_decode(roundie_network_store_t *store, const uint8_t *blob, size_t size)
{
    memset(store, 0, sizeof(*store));
    if (size != ROUNDIE_NETWORK_BLOB_SIZE || memcmp(blob, magic, sizeof(magic)) != 0 || blob[4] != BLOB_VERSION ||
        blob[5] > ROUNDIE_NETWORK_MAX) {
        return false;
    }
    uint32_t stored = 0;
    for (unsigned i = 0; i < 4u; i++) {
        stored |= (uint32_t)blob[ROUNDIE_NETWORK_BLOB_SIZE - 4u + i] << (8u * i);
    }
    if (stored != crc32(blob, ROUNDIE_NETWORK_BLOB_SIZE - 4u)) {
        return false;
    }
    const uint8_t count = blob[5];
    memcpy(store->entries, &blob[6], sizeof(store->entries));
    for (unsigned i = 0; i < count; i++) {
        const roundie_network_entry_t *entry = &store->entries[i];
        if (!valid(entry->ssid, entry->ssid_length, entry->password, entry->password_length)) {
            memset(store, 0, sizeof(*store));
            return false;
        }
    }
    store->count = count;
    return true;
}
