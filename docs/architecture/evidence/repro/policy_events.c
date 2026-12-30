/* ARCH-05: the real policy.c, events delivered in two steps or at once. */
#include <stdio.h>
#include <string.h>
#include "roundie_network_policy.h"
#define IP ROUNDIE_NETWORK_EVENT_GOT_IP
#define DISC ROUNDIE_NETWORK_EVENT_DISCONNECTED
#define ERR ROUNDIE_NETWORK_EVENT_RADIO_ERROR
static const char *const A[] = {"NOTHING", "START", "CONNECT", "STOP"};
static const char *const S[] = {"DISABLED", "NO_CONFIG", "IDLE", "CONNECTING", "ONLINE", "FAILED"};
static roundie_network_policy_t p;
static roundie_network_inputs_t in;
static void step(uint32_t now, uint32_t ev, const char *what)
{
    roundie_network_action_t a = roundie_network_policy_step(&p, now, &in, ev);
    uint32_t w = roundie_network_policy_wait_ms(&p, now);
    printf("  t=%-6u %-34s -> DO_%-8s state=%-10s index=%u wait=", now, what, A[a],
           S[roundie_network_policy_state(&p, &in)], p.index);
    printf(w == UINT32_MAX ? "UINT32_MAX\n" : "%u\n", w);
}
static void begin(const char *title)
{
    memset(&p, 0, sizeof(p));
    in = (roundie_network_inputs_t){.enabled = true, .networks = 2, .request = 1, .wanted = true};
    puts(title);
    step(0, 0, "request");
}
int main(void)
{
    begin("A. GOT_IP then DISCONNECTED, two steps");
    step(1000, IP, "GOT_IP");
    step(1001, DISC, "DISCONNECTED");
    begin("B. GOT_IP|DISCONNECTED in one step while connecting");
    step(1000, IP | DISC, "GOT_IP|DISCONNECTED");
    step(600000, 0, "10 min later, no event");
    in.request = 2;
    step(600001, 0, "a NEW request");
    in.wanted = false;
    step(600002, 0, "all users left");
    in.wanted = true; in.request = 3;
    step(605000, 0, "next request inside the linger");
    begin("C. DISCONNECTED then GOT_IP, two steps (stale DISC of net 0, IP of net 1)");
    step(1000, DISC, "DISCONNECTED");
    step(1001, IP, "GOT_IP");
    begin("D. both bits at once while already ONLINE (bit set has no order)");
    step(1000, IP, "GOT_IP");
    step(2000, IP | DISC, "GOT_IP|DISCONNECTED");
    begin("E. late GOT_IP of network 0 after the turn moved to network 1");
    step(15000, 0, "turn timeout");
    step(15001, IP, "late GOT_IP (network 0)");
    begin("F. late DISCONNECTED of network 0 after the turn moved to network 1");
    step(15000, 0, "turn timeout");
    step(15001, DISC, "late DISCONNECTED (network 0)");
    begin("G. generation change together with events, then a new session");
    in.generation++;
    step(1000, IP | DISC, "GOT_IP|DISC + list changed");
    step(1001, IP, "late GOT_IP, radio off");
    step(1002, IP | DISC, "late both in the new session");
    begin("H. session restart after RADIO_ERROR, late GOT_IP");
    step(1000, ERR | IP, "RADIO_ERROR|GOT_IP");
    in.request++;
    step(1001, IP, "new request + late GOT_IP");
    step(1002, IP, "late GOT_IP one step later");
    return 0;
}
