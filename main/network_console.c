#include "network_console.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_DEV_NETWORK
#include <stdio.h>
#include <string.h>

#include "roundie_network.h"
#include "roundie_network_command.h"

static const char *const states[] = {"disabled", "no-config", "idle", "connecting", "online", "failed"};

/* Replies never carry a password, and SSIDs only as base64 in LIST. */
void roundie_network_console(const char *line, bool discard)
{
    roundie_network_command_t command;
    roundie_network_command_parse(discard ? "" : line, &command);
    esp_err_t error = ESP_OK;
    switch (command.operation) {
    case ROUNDIE_NETWORK_COMMAND_ON:
    case ROUNDIE_NETWORK_COMMAND_OFF:
        roundie_network_set_enabled(command.operation == ROUNDIE_NETWORK_COMMAND_ON);
        error = roundie_network_store_switch() ? ESP_OK : ESP_FAIL;
        break;
    case ROUNDIE_NETWORK_COMMAND_CONNECT:
        roundie_network_hold(command.seconds * 1000u);
        break;
    case ROUNDIE_NETWORK_COMMAND_ADD:
        error = roundie_network_add(command.ssid, command.ssid_length, command.password, command.password_length);
        break;
    case ROUNDIE_NETWORK_COMMAND_REMOVE:
        error = roundie_network_remove(command.ssid, command.ssid_length);
        break;
    case ROUNDIE_NETWORK_COMMAND_STATUS:
    case ROUNDIE_NETWORK_COMMAND_LIST:
        break;
    case ROUNDIE_NETWORK_COMMAND_INVALID:
        error = ESP_ERR_INVALID_ARG;
        break;
    }
    if (command.operation == ROUNDIE_NETWORK_COMMAND_LIST) {
        char ssid[ROUNDIE_NETWORK_SSID_MAX];
        size_t length = 0;
        printf("\n!RN1 %s OK {\"ssids\":[", command.id);
        for (uint8_t i = 0; roundie_network_ssid(i, ssid, &length); i++) {
            char encoded[4u * ((ROUNDIE_NETWORK_SSID_MAX + 2u) / 3u) + 1u];
            roundie_network_base64(ssid, length, encoded);
            printf("%s\"%s\"", i == 0 ? "" : ",", encoded);
        }
        printf("]}\n");
    } else {
        roundie_network_status_t status;
        roundie_network_status(&status);
        printf("\n!RN1 %s %s {\"state\":\"%s\",\"enabled\":%u,\"radio\":%u,\"stored\":%u,\"rssi\":%d,\"error\":%d}\n",
               command.id, error == ESP_OK ? "OK" : "ERR", states[status.state], status.enabled, status.radio,
               status.stored, status.rssi, (int)error);
    }
    fflush(stdout); /* vfs-ok: console stdout, not /storage */
    memset(&command, 0, sizeof(command));
}
#endif
