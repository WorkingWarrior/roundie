#pragma once
/* Pure state of the ABI 4 power service (power4.c): no locking, host-tested. */
#include <stdbool.h>
#include "roundie_elf_power.h"
#include "rep/rep4_power.h"

typedef struct {
    bool available;               /* the last sample answered */
    uint32_t revision;
    rep_power_battery_t reported; /* last state posted to subscriptions */
    rep_power_battery_t latest;   /* last sample, returned by battery() */
} rep4_power_state_t;

/* Derives flags (hysteresis included) and applies the dead bands. True when
 * the change must be reported: revision increased and `reported` updated. */
bool rep4_power_update(rep4_power_state_t *state, const roundie_elf_power_sample_t *sample);

/* The REP_POWER_EVENT_BATTERY event of a reported state (handle 0). */
/* The event for a reported state, posted at posted_us (the event's
 * monotonic_us; the sample time is battery().sampled_us). */
void rep4_power_event(const rep_power_battery_t *battery, uint64_t posted_us, rep_event_v4_t *event);
