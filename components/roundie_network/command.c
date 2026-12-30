#include "roundie_network_command.h"

#include <string.h>

static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void roundie_network_base64(const char *bytes, size_t length, char *out)
{
    size_t at = 0;
    for (size_t i = 0; i < length; i += 3u) {
        const size_t left = length - i;
        uint32_t group = (uint32_t)(uint8_t)bytes[i] << 16;
        group |= left > 1u ? (uint32_t)(uint8_t)bytes[i + 1u] << 8 : 0u;
        group |= left > 2u ? (uint32_t)(uint8_t)bytes[i + 2u] : 0u;
        out[at++] = alphabet[group >> 18];
        out[at++] = alphabet[(group >> 12) & 63u];
        out[at++] = left > 1u ? alphabet[(group >> 6) & 63u] : '=';
        out[at++] = left > 2u ? alphabet[group & 63u] : '=';
    }
    out[at] = '\0';
}

static bool decode(const char *text, size_t length, char *out, size_t capacity, size_t *decoded)
{
    if (length == 0u || length % 4u != 0u) {
        return false;
    }
    size_t padding = text[length - 1u] == '=' ? (text[length - 2u] == '=' ? 2u : 1u) : 0u;
    const size_t total = length / 4u * 3u - padding;
    if (total > capacity) {
        return false;
    }
    uint32_t group = 0;
    size_t at = 0;
    for (size_t i = 0; i < length; i++) {
        uint32_t value = 0;
        if (i < length - padding) {
            const char *found = text[i] != '\0' ? strchr(alphabet, text[i]) : NULL;
            if (found == NULL) {
                return false;
            }
            value = (uint32_t)(found - alphabet);
        }
        group = (group << 6) | value;
        if (i % 4u == 3u) {
            for (unsigned byte = 0; byte < 3u && at < total; byte++) {
                out[at++] = (char)(group >> (16u - 8u * byte));
            }
            group = 0;
        }
    }
    *decoded = total;
    return true;
}

/* The next space-separated word; false at the end of the line. */
static bool word(const char **cursor, const char **start, size_t *length)
{
    if (**cursor == '\0') {
        return false;
    }
    *start = *cursor;
    *length = strcspn(*cursor, " ");
    *cursor += *length;
    if (**cursor == ' ') {
        (*cursor)++;
    }
    return *length > 0u;
}

static bool is(const char *start, size_t length, const char *name)
{
    return strlen(name) == length && memcmp(start, name, length) == 0;
}

void roundie_network_command_parse(const char *line, roundie_network_command_t *command)
{
    *command = (roundie_network_command_t){.operation = ROUNDIE_NETWORK_COMMAND_INVALID, .id = "00000000"};
    if (strncmp(line, "!RN1 ", 5) != 0) {
        return;
    }
    const char *cursor = line + 5;
    const char *start = NULL;
    size_t length = 0;
    if (!word(&cursor, &start, &length) || length != 8u || strspn(start, "0123456789abcdef") < 8u) {
        return;
    }
    memcpy(command->id, start, 8u);
    if (!word(&cursor, &start, &length)) {
        return;
    }
    roundie_network_operation_t operation = ROUNDIE_NETWORK_COMMAND_INVALID;
    static const struct {
        const char *name;
        roundie_network_operation_t operation;
    } names[] = {
        {"STATUS", ROUNDIE_NETWORK_COMMAND_STATUS}, {"LIST", ROUNDIE_NETWORK_COMMAND_LIST},
        {"ON", ROUNDIE_NETWORK_COMMAND_ON},         {"OFF", ROUNDIE_NETWORK_COMMAND_OFF},
        {"CONNECT", ROUNDIE_NETWORK_COMMAND_CONNECT}, {"ADD", ROUNDIE_NETWORK_COMMAND_ADD},
        {"REMOVE", ROUNDIE_NETWORK_COMMAND_REMOVE},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (is(start, length, names[i].name)) {
            operation = names[i].operation;
        }
    }
    if (operation == ROUNDIE_NETWORK_COMMAND_CONNECT) {
        if (!word(&cursor, &start, &length) || length > 3u) {
            return;
        }
        for (size_t i = 0; i < length; i++) {
            if (start[i] < '0' || start[i] > '9') {
                return;
            }
            command->seconds = command->seconds * 10u + (uint32_t)(start[i] - '0');
        }
        if (command->seconds == 0u || command->seconds > ROUNDIE_NETWORK_CONNECT_SECONDS_MAX) {
            return;
        }
    }
    if (operation == ROUNDIE_NETWORK_COMMAND_ADD || operation == ROUNDIE_NETWORK_COMMAND_REMOVE) {
        if (!word(&cursor, &start, &length) ||
            !decode(start, length, command->ssid, sizeof(command->ssid), &command->ssid_length)) {
            return;
        }
    }
    if (operation == ROUNDIE_NETWORK_COMMAND_ADD) {
        if (!word(&cursor, &start, &length) ||
            (!is(start, length, "-") &&
             !decode(start, length, command->password, sizeof(command->password), &command->password_length))) {
            return;
        }
    }
    if (*cursor == '\0') {
        command->operation = operation;
    }
}
