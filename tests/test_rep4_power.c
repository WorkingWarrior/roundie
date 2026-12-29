/* ABI 4 power service state (components/roundie_elf/power4_state.c): flags,
 * LOW/CRITICAL hysteresis, dead bands, external power without a sense line,
 * an unanswered chip, and the event record. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/power4_state.h"

static roundie_elf_power_sample_t gauge(uint16_t percent)
{
    roundie_elf_power_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.answered = true;
    sample.present = true;
    sample.percent_valid = true;
    sample.percent = percent;
    sample.voltage_valid = true;
    sample.voltage_mv = 3900;
    sample.current_valid = true;
    sample.current_ma = -120;
    sample.temperature_valid = true;
    sample.temperature_deci_c = 251;
    sample.sampled_us = 1000;
    return sample;
}

static void test_first_and_values(void)
{
    rep4_power_state_t state;
    memset(&state, 0, sizeof(state));
    roundie_elf_power_sample_t sample = gauge(50);
    assert(rep4_power_update(&state, &sample));
    assert(state.available && state.revision == 1);
    const rep_power_battery_t *got = &state.latest;
    assert(got->struct_size == sizeof(*got) && got->revision == 1);
    assert(got->flags == (REP_POWER_PRESENT | REP_POWER_PERCENT_VALID | REP_POWER_VOLTAGE_VALID |
                          REP_POWER_CURRENT_VALID | REP_POWER_TEMPERATURE_VALID));
    assert(got->percent == 50 && got->voltage_mv == 3900 && got->current_ma == -120);
    assert(got->temperature_deci_c == 251 && got->sampled_us == 1000);
    assert(memcmp(&state.reported, &state.latest, sizeof(state.latest)) == 0);
    /* Same sample: nothing to report. */
    assert(!rep4_power_update(&state, &sample) && state.revision == 1);
}

static void test_dead_bands(void)
{
    rep4_power_state_t state;
    memset(&state, 0, sizeof(state));
    roundie_elf_power_sample_t sample = gauge(50);
    assert(rep4_power_update(&state, &sample));
    /* Inside every band: not reported, but battery() sees the new values. */
    sample.voltage_mv = 3900 + REP_POWER_DEADBAND_MV - 1;
    sample.current_ma = (int16_t)(-120 - (int16_t)REP_POWER_DEADBAND_MA + 1);
    sample.temperature_deci_c = 251 + REP_POWER_DEADBAND_DECI_C - 1;
    sample.sampled_us = 2000;
    assert(!rep4_power_update(&state, &sample));
    assert(state.latest.voltage_mv == 3900 + REP_POWER_DEADBAND_MV - 1 && state.latest.sampled_us == 2000);
    assert(state.latest.revision == 1 && state.reported.voltage_mv == 3900);
    /* The band is measured from the last reported value, so drift adds up. */
    sample.voltage_mv = 3900 + REP_POWER_DEADBAND_MV;
    assert(rep4_power_update(&state, &sample) && state.revision == 2 && state.reported.voltage_mv == 3920);
    sample.voltage_mv = 3920 - REP_POWER_DEADBAND_MV;
    assert(rep4_power_update(&state, &sample) && state.revision == 3);
    /* A report takes every value as the new base. */
    assert(state.reported.current_ma == -120 - (int16_t)REP_POWER_DEADBAND_MA + 1);
    sample.current_ma = (int16_t)(state.reported.current_ma - (int16_t)REP_POWER_DEADBAND_MA);
    assert(rep4_power_update(&state, &sample) && state.revision == 4);
    sample.temperature_deci_c = (int16_t)(state.reported.temperature_deci_c + REP_POWER_DEADBAND_DECI_C);
    assert(rep4_power_update(&state, &sample) && state.revision == 5);
    /* A percent step is always reported. */
    sample.percent = 49;
    assert(rep4_power_update(&state, &sample) && state.reported.percent == 49);
}

static void test_levels(void)
{
    rep4_power_state_t state;
    memset(&state, 0, sizeof(state));
    roundie_elf_power_sample_t sample = gauge(REP_POWER_LOW_PERCENT + 1);
    assert(rep4_power_update(&state, &sample));
    assert((state.reported.flags & (REP_POWER_LOW | REP_POWER_CRITICAL)) == 0);
    sample.percent = REP_POWER_LOW_PERCENT;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_LOW) != 0);
    /* Hysteresis: LOW stays until threshold + hysteresis. */
    sample.percent = REP_POWER_LOW_PERCENT + REP_POWER_HYSTERESIS_PERCENT - 1;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_LOW) != 0);
    sample.percent = REP_POWER_LOW_PERCENT + REP_POWER_HYSTERESIS_PERCENT;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_LOW) == 0);
    /* Entering from above does not use the hysteresis. */
    sample.percent = REP_POWER_LOW_PERCENT + 1;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_LOW) == 0);
    sample.percent = REP_POWER_CRITICAL_PERCENT;
    assert(rep4_power_update(&state, &sample));
    assert((state.reported.flags & (REP_POWER_LOW | REP_POWER_CRITICAL)) == (REP_POWER_LOW | REP_POWER_CRITICAL));
    sample.percent = REP_POWER_CRITICAL_PERCENT + REP_POWER_HYSTERESIS_PERCENT - 1;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_CRITICAL) != 0);
    sample.percent = REP_POWER_CRITICAL_PERCENT + REP_POWER_HYSTERESIS_PERCENT;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_CRITICAL) == 0);
    assert((state.reported.flags & REP_POWER_LOW) != 0);
    /* No valid percent: neither level, and no percent. */
    sample.percent = 1;
    sample.percent_valid = false;
    assert(rep4_power_update(&state, &sample));
    assert((state.reported.flags & (REP_POWER_LOW | REP_POWER_CRITICAL | REP_POWER_PERCENT_VALID)) == 0);
    assert(state.reported.percent == 0);
    /* A percent above 100 is not valid. */
    sample.percent_valid = true;
    sample.percent = 101;
    assert(!rep4_power_update(&state, &sample) && (state.latest.flags & REP_POWER_PERCENT_VALID) == 0);
    sample.percent = 0;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_CRITICAL) != 0);
}

static void test_source_and_charge(void)
{
    rep4_power_state_t state;
    memset(&state, 0, sizeof(state));
    /* No sense line (1.85B): external power only while charging. */
    roundie_elf_power_sample_t sample = gauge(60);
    assert(rep4_power_update(&state, &sample));
    assert((state.reported.flags & (REP_POWER_EXTERNAL_POWER | REP_POWER_CHARGING)) == 0);
    sample.charging = true;
    sample.current_ma = 300;
    assert(rep4_power_update(&state, &sample));
    assert((state.reported.flags & (REP_POWER_EXTERNAL_POWER | REP_POWER_CHARGING)) ==
           (REP_POWER_EXTERNAL_POWER | REP_POWER_CHARGING));
    /* charge_done without its valid bit is ignored. */
    sample.charge_done = true;
    assert(!rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_FULL) == 0);

    /* A sense line (1.75C): set and clear as sensed, also without charging. */
    memset(&state, 0, sizeof(state));
    sample = gauge(100);
    sample.estimated = true;
    sample.external_power_valid = true;
    sample.external_power = true;
    sample.charge_done_valid = true;
    sample.charge_done = true;
    assert(rep4_power_update(&state, &sample));
    assert((state.reported.flags & (REP_POWER_EXTERNAL_POWER | REP_POWER_FULL | REP_POWER_ESTIMATED)) ==
           (REP_POWER_EXTERNAL_POWER | REP_POWER_FULL | REP_POWER_ESTIMATED));
    assert((state.reported.flags & REP_POWER_CHARGING) == 0);
    sample.external_power = false;
    sample.charge_done = false;
    assert(rep4_power_update(&state, &sample));
    assert((state.reported.flags & (REP_POWER_EXTERNAL_POWER | REP_POWER_FULL)) == 0);
    /* With a sense line, charging does not imply external power. */
    sample.charging = true;
    assert(rep4_power_update(&state, &sample) && (state.reported.flags & REP_POWER_EXTERNAL_POWER) == 0);
}

static void test_absent_and_unanswered(void)
{
    rep4_power_state_t state;
    memset(&state, 0, sizeof(state));
    /* Before any sample, and with a chip that does not answer: unavailable. */
    roundie_elf_power_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    assert(!rep4_power_update(&state, &sample) && !state.available && state.revision == 0);
    /* A battery that is absent: answered, every value invalid. */
    sample.answered = true;
    sample.voltage_valid = true;
    sample.voltage_mv = 5000;
    sample.charging = true;
    sample.external_power_valid = true;
    sample.external_power = true;
    assert(rep4_power_update(&state, &sample) && state.available);
    assert(state.reported.flags == REP_POWER_EXTERNAL_POWER && state.reported.voltage_mv == 0);
    /* Losing the chip is reported once; coming back too. */
    roundie_elf_power_sample_t lost;
    memset(&lost, 0, sizeof(lost));
    uint32_t revision = state.revision;
    assert(rep4_power_update(&state, &lost) && !state.available && state.revision == revision + 1);
    assert(!rep4_power_update(&state, &lost) && state.revision == revision + 1);
    sample = gauge(40);
    assert(rep4_power_update(&state, &sample) && state.available && state.revision == revision + 2);
    /* Back with exactly the values reported before the loss: still reported,
     * since subscribers saw nothing while it was unavailable. */
    assert(rep4_power_update(&state, &lost) && !state.available);
    assert(rep4_power_update(&state, &sample) && state.available && state.revision == revision + 4);
}

static void test_event(void)
{
    rep4_power_state_t state;
    memset(&state, 0, sizeof(state));
    roundie_elf_power_sample_t sample = gauge(33);
    sample.sampled_us = 123456789;
    assert(rep4_power_update(&state, &sample));
    rep_event_v4_t event;
    memset(&event, 0xA5, sizeof(event));
    rep4_power_event(&state.reported, 987654321, &event);
    assert(event.service == REP_SVC_POWER && event.kind == REP_POWER_EVENT_BATTERY);
    assert(event.handle == 0 && event.flags == 0 && event.status == 0 && event.dropped == 0);
    assert(event.revision == state.revision && event.monotonic_us == 987654321);
    assert(event.payload_length == sizeof(rep_power_battery_event_t));
    rep_power_battery_event_t payload;
    memcpy(&payload, event.data, sizeof(payload));
    assert(payload.flags == state.reported.flags && payload.percent == 33 && payload.voltage_mv == 3900);
    assert(payload.current_ma == -120 && payload.temperature_deci_c == 251 && payload.reserved == 0);
    for (unsigned i = sizeof(payload); i < REP_EVENT_DATA_SIZE; i++) {
        assert(event.data[i] == 0);
    }
}

int main(void)
{
    test_first_and_values();
    test_dead_bands();
    test_levels();
    test_source_and_charge();
    test_absent_and_unanswered();
    test_event();
    puts("rep4 power: OK");
    return 0;
}
