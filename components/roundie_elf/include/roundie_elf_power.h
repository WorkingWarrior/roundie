#pragma once
/* Board-neutral input of the ABI 4 power service (power4.c). No ESP-IDF
 * dependency: the pure state logic is host-tested. */
#include <stdbool.h>
#include <stdint.h>

/* A battery sample in board-neutral terms, for the ABI 4 power service
 * (section 12.10). The board's sensor task fills it from its own reading;
 * answered false means the measuring chip did not answer. */
typedef struct {
    bool answered;
    bool present;
    bool percent_valid;
    bool estimated;            /* percent not from a calibrated gauge */
    bool voltage_valid;
    bool current_valid;
    bool temperature_valid;
    bool charging;
    bool external_power_valid; /* the board senses USB power */
    bool external_power;
    bool charge_done_valid;    /* the charger reports charge complete */
    bool charge_done;
    uint16_t percent;
    uint16_t voltage_mv;
    int16_t current_ma;        /* positive while charging */
    int16_t temperature_deci_c;
    int64_t sampled_us;        /* roundie_time_us() of the reading */
} roundie_elf_power_sample_t;

/* Once at boot, before any application: the power features this board can
 * report (REP_POWER_F_*, rep/rep4_power.h); 0 leaves the service ABSENT. */
void roundie_elf_power4_configure(uint32_t features);
/* Any task, never blocks for long: the latest sample. Posts a battery event
 * to the subscriptions when the reported state changed. */
void roundie_elf_power4_update(const roundie_elf_power_sample_t *sample);
