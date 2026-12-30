#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "roundie_network_command.h"
#include "roundie_network_credentials.h"
#include "roundie_network_policy.h"

static roundie_network_policy_t policy;
static roundie_network_inputs_t inputs;

static roundie_network_action_t step(uint32_t now, uint32_t events)
{
    return roundie_network_policy_step(&policy, now, &inputs, events);
}

static void policy_tests(void)
{
    inputs = (roundie_network_inputs_t){.enabled = true, .networks = 2, .request = 1, .wanted = true};
    /* Start, time out on the first network, connect to the second. The clock wraps. */
    const uint32_t t = UINT32_MAX - 1000u;
    assert(step(t, 0) == ROUNDIE_NETWORK_DO_START && policy.index == 0);
    assert(step(t + 1, 0) == ROUNDIE_NETWORK_DO_NOTHING);
    assert(roundie_network_policy_state(&policy, &inputs) == ROUNDIE_NETWORK_CONNECTING);
    assert(step(t + ROUNDIE_NETWORK_CONNECT_MS, 0) == ROUNDIE_NETWORK_DO_CONNECT && policy.index == 1);
    assert(step(t + 16000u, ROUNDIE_NETWORK_EVENT_GOT_IP) == ROUNDIE_NETWORK_DO_NOTHING);
    assert(roundie_network_policy_state(&policy, &inputs) == ROUNDIE_NETWORK_ONLINE);
    assert(roundie_network_policy_wait_ms(&policy, t + 16000u) == UINT32_MAX);
    /* The access point goes: the networks are tried again until the attempt
     * has lasted long enough, then nothing until a request. */
    assert(step(20000, ROUNDIE_NETWORK_EVENT_DISCONNECTED) == ROUNDIE_NETWORK_DO_CONNECT && policy.index == 0);
    assert(step(20001, ROUNDIE_NETWORK_EVENT_DISCONNECTED) == ROUNDIE_NETWORK_DO_CONNECT && policy.index == 1);
    assert(step(22500, ROUNDIE_NETWORK_EVENT_DISCONNECTED) == ROUNDIE_NETWORK_DO_CONNECT && policy.index == 0);
    assert(step(34000, ROUNDIE_NETWORK_EVENT_DISCONNECTED) == ROUNDIE_NETWORK_DO_CONNECT && policy.index == 1);
    assert(step(35000, ROUNDIE_NETWORK_EVENT_DISCONNECTED) == ROUNDIE_NETWORK_DO_STOP);
    assert(roundie_network_policy_state(&policy, &inputs) == ROUNDIE_NETWORK_FAILED);
    assert(step(90000, 0) == ROUNDIE_NETWORK_DO_NOTHING);
    inputs.request = 2;
    assert(step(90001, 0) == ROUNDIE_NETWORK_DO_START && policy.index == 0);
    /* Online, then unused: off after the linger; a new user cancels it. */
    assert(step(90002, ROUNDIE_NETWORK_EVENT_GOT_IP) == ROUNDIE_NETWORK_DO_NOTHING);
    inputs.wanted = false;
    assert(step(100000, 0) == ROUNDIE_NETWORK_DO_NOTHING);
    assert(roundie_network_policy_wait_ms(&policy, 100000) == ROUNDIE_NETWORK_LINGER_MS);
    inputs.wanted = true;
    assert(step(105000, 0) == ROUNDIE_NETWORK_DO_NOTHING);
    inputs.wanted = false;
    assert(step(106000, 0) == ROUNDIE_NETWORK_DO_NOTHING);
    assert(step(115999, 0) == ROUNDIE_NETWORK_DO_NOTHING);
    assert(step(116000, 0) == ROUNDIE_NETWORK_DO_STOP);
    assert(roundie_network_policy_state(&policy, &inputs) == ROUNDIE_NETWORK_IDLE);
    /* Unused while connecting, switch off, sleep and a changed list stop at once. */
    inputs.wanted = true;
    assert(step(120000, 0) == ROUNDIE_NETWORK_DO_START);
    inputs.wanted = false;
    assert(step(120001, 0) == ROUNDIE_NETWORK_DO_STOP);
    inputs.wanted = true;
    assert(step(120002, 0) == ROUNDIE_NETWORK_DO_START);
    inputs.blocked = true;
    assert(step(120003, 0) == ROUNDIE_NETWORK_DO_STOP && step(120004, 0) == ROUNDIE_NETWORK_DO_NOTHING);
    inputs.blocked = false;
    assert(step(120005, 0) == ROUNDIE_NETWORK_DO_START);
    inputs.generation++;
    assert(step(120006, 0) == ROUNDIE_NETWORK_DO_STOP && step(120007, 0) == ROUNDIE_NETWORK_DO_START);
    inputs.enabled = false;
    assert(step(120008, 0) == ROUNDIE_NETWORK_DO_STOP);
    assert(roundie_network_policy_state(&policy, &inputs) == ROUNDIE_NETWORK_DISABLED);
    inputs.enabled = true;
    assert(step(120009, 0) == ROUNDIE_NETWORK_DO_START);
    assert(step(120010, ROUNDIE_NETWORK_EVENT_RADIO_ERROR) == ROUNDIE_NETWORK_DO_STOP);
    inputs.networks = 0;
    assert(roundie_network_policy_state(&policy, &inputs) == ROUNDIE_NETWORK_NO_CONFIG);
}

static void store_tests(void)
{
    static roundie_network_store_t store, copy;
    static uint8_t blob[ROUNDIE_NETWORK_BLOB_SIZE];
    assert(roundie_network_store_add(&store, "open", 4, "", 0) == ROUNDIE_NETWORK_STORE_OK);
    assert(roundie_network_store_add(&store, "home", 4, "short", 5) == ROUNDIE_NETWORK_STORE_INVALID);
    assert(roundie_network_store_add(&store, "home", 4, "password1", 9) == ROUNDIE_NETWORK_STORE_OK);
    assert(roundie_network_store_add(&store, "home", 4, "password2", 9) == ROUNDIE_NETWORK_STORE_OK);
    assert(store.count == 2);
    assert(roundie_network_store_add(&store, "c", 1, "", 0) == ROUNDIE_NETWORK_STORE_OK);
    assert(roundie_network_store_add(&store, "d", 1, "", 0) == ROUNDIE_NETWORK_STORE_OK);
    assert(roundie_network_store_add(&store, "e", 1, "", 0) == ROUNDIE_NETWORK_STORE_FULL);
    char hex[64];
    memset(hex, 'g', sizeof(hex));
    assert(roundie_network_store_add(&store, "d", 1, hex, sizeof(hex)) == ROUNDIE_NETWORK_STORE_INVALID);
    assert(roundie_network_store_remove(&store, "open", 4) == ROUNDIE_NETWORK_STORE_OK);
    assert(roundie_network_store_remove(&store, "open", 4) == ROUNDIE_NETWORK_STORE_NOT_FOUND);
    assert(store.count == 3 && memcmp(store.entries[0].ssid, "home", 4) == 0);
    roundie_network_store_encode(&store, blob);
    assert(roundie_network_store_decode(&copy, blob, sizeof(blob)) && memcmp(&copy, &store, sizeof(store)) == 0);
    blob[10] ^= 1;
    assert(!roundie_network_store_decode(&copy, blob, sizeof(blob)) && copy.count == 0);
    assert(!roundie_network_store_decode(&copy, blob, sizeof(blob) - 1));
}

static void command_tests(void)
{
    static roundie_network_command_t command;
    roundie_network_command_parse("!RN1 0123abcd ADD aG9tZQ== cGFzc3dvcmQx", &command);
    assert(command.operation == ROUNDIE_NETWORK_COMMAND_ADD && command.ssid_length == 4 &&
           memcmp(command.ssid, "home", 4) == 0 && command.password_length == 9 &&
           memcmp(command.password, "password1", 9) == 0);
    roundie_network_command_parse("!RN1 0123abcd ADD aG9tZQ== -", &command);
    assert(command.operation == ROUNDIE_NETWORK_COMMAND_ADD && command.password_length == 0);
    roundie_network_command_parse("!RN1 0123abcd CONNECT 60", &command);
    assert(command.operation == ROUNDIE_NETWORK_COMMAND_CONNECT && command.seconds == 60);
    static const char *const bad[] = {
        "!RN1 0123abcd CONNECT 0", "!RN1 0123abcd CONNECT 601", "!RN1 0123abcd ADD aG9tZQ==",
        "!RN1 0123abcd ADD a*== -", "!RN1 0123abcd STATUS x", "!RN1 XYZ STATUS", "!RN1 0123abcd NOPE",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        roundie_network_command_parse(bad[i], &command);
        assert(command.operation == ROUNDIE_NETWORK_COMMAND_INVALID);
    }
    char encoded[16];
    roundie_network_base64("home", 4, encoded);
    assert(strcmp(encoded, "aG9tZQ==") == 0);
}

int main(void)
{
    policy_tests();
    store_tests();
    command_tests();
    puts("network: PASS");
    return 0;
}
