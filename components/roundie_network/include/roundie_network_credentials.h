#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The stored Wi-Fi networks (section 12.14.6), without ESP-IDF. Passwords are
 * never logged or reported. */

#define ROUNDIE_NETWORK_MAX 4u
#define ROUNDIE_NETWORK_SSID_MAX 32u
#define ROUNDIE_NETWORK_PASSWORD_MAX 64u

typedef struct {
    uint8_t ssid_length;     /* 1..32 */
    uint8_t password_length; /* 0 (open), 8..63, or 64 hexadecimal digits */
    char ssid[ROUNDIE_NETWORK_SSID_MAX];
    char password[ROUNDIE_NETWORK_PASSWORD_MAX];
} roundie_network_entry_t;

typedef struct {
    uint8_t count;
    roundie_network_entry_t entries[ROUNDIE_NETWORK_MAX];
} roundie_network_store_t;

/* magic, version, count, entries, checksum */
#define ROUNDIE_NETWORK_BLOB_SIZE (4u + 1u + 1u + ROUNDIE_NETWORK_MAX * sizeof(roundie_network_entry_t) + 4u)

typedef enum {
    ROUNDIE_NETWORK_STORE_OK,
    ROUNDIE_NETWORK_STORE_INVALID,
    ROUNDIE_NETWORK_STORE_FULL,
    ROUNDIE_NETWORK_STORE_NOT_FOUND,
} roundie_network_store_result_t;

/* Adds a network, or replaces the password of one with the same SSID. */
roundie_network_store_result_t roundie_network_store_add(roundie_network_store_t *store, const char *ssid,
                                                        size_t ssid_length, const char *password,
                                                        size_t password_length);
roundie_network_store_result_t roundie_network_store_remove(roundie_network_store_t *store, const char *ssid,
                                                           size_t ssid_length);
void roundie_network_store_encode(const roundie_network_store_t *store, uint8_t blob[ROUNDIE_NETWORK_BLOB_SIZE]);
/* False, with an empty store, for another size or version or a damaged blob. */
bool roundie_network_store_decode(roundie_network_store_t *store, const uint8_t *blob, size_t size);
