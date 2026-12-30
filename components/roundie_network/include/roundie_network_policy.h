#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * The radio policy of docs/device-services.md section 12.14.5, without
 * ESP-IDF: the radio runs only while somebody wants the network. One caller
 * at a time.
 */

/* One network's turn lasts at most this long, and an attempt over the stored
 * networks is not given up before it: a missing access point is reported
 * within seconds, so the networks are tried again until then. */
#define ROUNDIE_NETWORK_CONNECT_MS 15000u
#define ROUNDIE_NETWORK_LINGER_MS 10000u  /* after the last user left */

typedef enum {
    ROUNDIE_NETWORK_DISABLED, /* the user's Wi-Fi switch is off */
    ROUNDIE_NETWORK_NO_CONFIG,
    ROUNDIE_NETWORK_IDLE, /* configured, radio off */
    ROUNDIE_NETWORK_CONNECTING,
    ROUNDIE_NETWORK_ONLINE,
    ROUNDIE_NETWORK_FAILED, /* not retried until the next request */
} roundie_network_state_t;

typedef struct {
    bool enabled;
    bool blocked; /* sleep or firmware update: no radio */
    bool wanted;  /* a user or a diagnostic hold */
    uint8_t networks;
    uint32_t request;    /* grows with every new request */
    uint32_t generation; /* grows when the stored networks change */
} roundie_network_inputs_t;

#define ROUNDIE_NETWORK_EVENT_GOT_IP 1u
#define ROUNDIE_NETWORK_EVENT_DISCONNECTED 2u
#define ROUNDIE_NETWORK_EVENT_RADIO_ERROR 4u

typedef enum {
    ROUNDIE_NETWORK_DO_NOTHING,
    ROUNDIE_NETWORK_DO_START,   /* radio on, then connect to `index` */
    ROUNDIE_NETWORK_DO_CONNECT, /* radio already on */
    ROUNDIE_NETWORK_DO_STOP,    /* stop and de-initialise */
} roundie_network_action_t;

typedef struct {
    bool radio;
    bool online;
    bool failed;
    bool lingering;
    uint8_t index;
    uint32_t failed_request;
    uint32_t generation;
    uint32_t deadline_ms; /* meaningful while connecting or lingering */
    uint32_t since_ms;    /* start of the attempt */
} roundie_network_policy_t;

/* One transition. The caller performs the returned action and calls again
 * until it returns DO_NOTHING; `events` belong to the first call only.
 * `now_ms` may wrap. */
roundie_network_action_t roundie_network_policy_step(roundie_network_policy_t *policy, uint32_t now_ms,
                                                    const roundie_network_inputs_t *inputs, uint32_t events);
roundie_network_state_t roundie_network_policy_state(const roundie_network_policy_t *policy,
                                                     const roundie_network_inputs_t *inputs);
/* Milliseconds until the policy needs a step without an event; UINT32_MAX:
 * only an event or changed inputs can move it. */
uint32_t roundie_network_policy_wait_ms(const roundie_network_policy_t *policy, uint32_t now_ms);
