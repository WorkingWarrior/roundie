#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "roundie_network_credentials.h"

/*
 * The development serial command (tools/roundie_network.py):
 *   !RN1 <8 hex> STATUS | LIST | ON | OFF | CONNECT <seconds>
 *   !RN1 <8 hex> ADD <ssid base64> <password base64, or - for open>
 *   !RN1 <8 hex> REMOVE <ssid base64>
 */

#define ROUNDIE_NETWORK_CONNECT_SECONDS_MAX 600u

typedef enum {
    ROUNDIE_NETWORK_COMMAND_INVALID,
    ROUNDIE_NETWORK_COMMAND_STATUS,
    ROUNDIE_NETWORK_COMMAND_LIST,
    ROUNDIE_NETWORK_COMMAND_ON,
    ROUNDIE_NETWORK_COMMAND_OFF,
    ROUNDIE_NETWORK_COMMAND_CONNECT,
    ROUNDIE_NETWORK_COMMAND_ADD,
    ROUNDIE_NETWORK_COMMAND_REMOVE,
} roundie_network_operation_t;

typedef struct {
    roundie_network_operation_t operation;
    char id[9]; /* "00000000" when the line has none */
    uint32_t seconds;
    size_t ssid_length;
    size_t password_length;
    char ssid[ROUNDIE_NETWORK_SSID_MAX];
    char password[ROUNDIE_NETWORK_PASSWORD_MAX];
} roundie_network_command_t;

void roundie_network_command_parse(const char *line, roundie_network_command_t *command);
/* Standard base64 with padding; `out` needs 4 * ((length + 2) / 3) + 1. */
void roundie_network_base64(const char *bytes, size_t length, char *out);
