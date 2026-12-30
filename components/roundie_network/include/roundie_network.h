#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "roundie_network_credentials.h"
#include "roundie_network_policy.h"

/*
 * The system's Wi-Fi (section 12.14). The driver, its buffers and the worker
 * task exist only while somebody wants the network. The network interface and
 * the event loop, which ESP-IDF cannot remove again, and the driver's one-time
 * locks are created at boot, or with the first network added, when the switch
 * is on and a network is stored. No call here logs an SSID or a password. Any task unless
 * noted; no call waits for the radio.
 */

/* Once, after NVS, in normal mode only (never Safe Mode or USB storage mode). */
esp_err_t roundie_network_init(void);

/* The user's Wi-Fi switch. Setting it takes effect at once; store_switch()
 * writes it to flash and belongs to a task that may wait for that. */
bool roundie_network_enabled(void);
void roundie_network_set_enabled(bool enabled);
bool roundie_network_store_switch(void); /* false: not stored */

/* A user of the network: the radio runs while one exists, and 10 s longer. */
void roundie_network_acquire(void);
void roundie_network_release(void);
/* A diagnostic user that leaves by itself. */
void roundie_network_hold(uint32_t milliseconds);

/* Reasons for no radio, whoever wants it. */
#define ROUNDIE_NETWORK_BLOCK_SLEEP 1u
#define ROUNDIE_NETWORK_BLOCK_UPDATE 2u
#define ROUNDIE_NETWORK_BLOCK_RESTART 4u
void roundie_network_block(uint32_t reason, bool blocked);
/* The driver is removed. False while it starts, runs or stops, and after a
 * failed teardown: after block(), poll this until the step's deadline. */
bool roundie_network_off(void);

typedef struct {
    roundie_network_state_t state;
    uint8_t stored;
    bool enabled;
    bool radio;
    int8_t rssi; /* dBm while online, else 0 */
} roundie_network_status_t;

void roundie_network_status(roundie_network_status_t *status);
/* Change and store the list. Flash writes: never the GUI task, and one caller
 * at a time. */
esp_err_t roundie_network_add(const char *ssid, size_t ssid_length, const char *password, size_t password_length);
esp_err_t roundie_network_remove(const char *ssid, size_t ssid_length);
/* Copies the SSID at `index`; false past the end. */
bool roundie_network_ssid(uint8_t index, char ssid[ROUNDIE_NETWORK_SSID_MAX], size_t *length);
