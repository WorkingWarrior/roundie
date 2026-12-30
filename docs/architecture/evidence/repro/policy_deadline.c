/* ARCH-06: how long an attempt lasts, and what a caller with its own deadline sees. */
#include <stdio.h>
#include <string.h>
#include "roundie_network_policy.h"
static roundie_network_policy_t p;
static roundie_network_inputs_t in;
/* Each network either stays silent (0) or reports DISCONNECTED after ms[i]. */
static uint32_t attempt(uint8_t networks, const uint32_t *ms)
{
    memset(&p, 0, sizeof(p));
    in = (roundie_network_inputs_t){.enabled = true, .networks = networks, .request = 1, .wanted = true};
    uint32_t now = 0, turns = 1, turn_at = 0;
    (void)roundie_network_policy_step(&p, 0, &in, 0);
    for (;;) {
        uint32_t wait = roundie_network_policy_wait_ms(&p, now), event = 0;
        uint32_t d = ms[p.index];
        if (d != 0 && turn_at + d - now < wait) { wait = turn_at + d - now; event = ROUNDIE_NETWORK_EVENT_DISCONNECTED; }
        now += wait;
        roundie_network_action_t a = roundie_network_policy_step(&p, now, &in, event);
        if (a == ROUNDIE_NETWORK_DO_CONNECT) { turns++; turn_at = now; }
        if (a == ROUNDIE_NETWORK_DO_STOP) break;
    }
    printf("FAILED after %6u ms, %2u turns\n", now, turns);
    return now;
}
int main(void)
{
    printf("4 networks, all silent (associated, no DHCP):       "); attempt(4, (uint32_t[]){0, 0, 0, 0});
    printf("4 networks, all absent (2.5 s each, measured):      "); attempt(4, (uint32_t[]){2500, 2500, 2500, 2500});
    /* The end is checked only at the end of a round: a round that ends at
     * 14.9 s is followed by a whole second round. */
    printf("4 networks, 3.7 s then silent on the second round:  ");
    memset(&p, 0, sizeof(p));
    in = (roundie_network_inputs_t){.enabled = true, .networks = 4, .request = 1, .wanted = true};
    uint32_t now = 0;
    (void)roundie_network_policy_step(&p, 0, &in, 0);
    for (int i = 0; i < 4; i++) { now += 3700; (void)roundie_network_policy_step(&p, now, &in, ROUNDIE_NETWORK_EVENT_DISCONNECTED); }
    while (p.radio) { now += roundie_network_policy_wait_ms(&p, now); (void)roundie_network_policy_step(&p, now, &in, 0); }
    printf("FAILED after %6u ms\n", now);

    puts("Caller with a 15 s deadline, network 0 silent, network 1 good; one request a minute:");
    memset(&p, 0, sizeof(p));
    in = (roundie_network_inputs_t){.enabled = true, .networks = 2};
    unsigned reached = 0;
    for (uint32_t r = 0; r < 10; r++) {
        const uint32_t t = r * 60000u;
        in.request++; in.wanted = true;
        (void)roundie_network_policy_step(&p, t, &in, 0);
        for (uint32_t ms = 10; ms < 15000; ms += 10) { (void)roundie_network_policy_step(&p, t + ms, &in, 0); reached += p.index == 1; }
        in.wanted = false; /* the request timed out: release() */
        roundie_network_action_t a = roundie_network_policy_step(&p, t + 14999, &in, 0);
        if (a != ROUNDIE_NETWORK_DO_STOP) puts("unexpected");
    }
    printf("  10 requests, steps spent on network 1: %u (never tried: %s)\n", reached, reached == 0 ? "yes" : "no");

    puts("Second user joins at 14.0 s of an attempt that fails at 15.0 s:");
    memset(&p, 0, sizeof(p));
    in = (roundie_network_inputs_t){.enabled = true, .networks = 1, .request = 1, .wanted = true};
    (void)roundie_network_policy_step(&p, 0, &in, 0);
    in.request = 2;
    (void)roundie_network_policy_step(&p, 14000, &in, 0);
    (void)roundie_network_policy_step(&p, 15000, &in, 0);
    printf("  state=%d (5=FAILED), own time on air 1.0 s, no new attempt: action=%d\n",
           roundie_network_policy_state(&p, &in), roundie_network_policy_step(&p, 15001, &in, 0));
    return 0;
}
