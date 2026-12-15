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

/* Power leases (minor 1) and the display service, driven by the GUI task,
 * which owns the screen (section 11, 12.3). */
typedef struct {
    bool keep_on;        /* hold the screen on: an application keep-on lease */
    bool brightness_set; /* use `brightness` instead of the user's level */
    uint8_t brightness;  /* percent, already capped by the battery policy */
} roundie_elf_power_effects_t;

#define ROUNDIE_ELF_USER_SCREEN_OFF 0x1U /* the user turned the screen off */

/* GUI task, every iteration while the screen is managed: ends leases that
 * expired, were released or are refused by the battery; a change of the
 * user's brightness revokes a brightness lease. Writes what to apply. */
void roundie_elf_power4_poll(int64_t now_us, uint8_t user_brightness, roundie_elf_power_effects_t *out);
/* E5b.1: when the GUI must poll again (INT64_MAX: no lease is held). While
 * one is held: its expiry, but at most ROUNDIE_ELF_POWER4_REAP_US away, since
 * closing a lease handle does not wake the GUI. */
#define ROUNDIE_ELF_POWER4_REAP_US 250000
int64_t roundie_elf_power4_next_poll(int64_t now_us);
/* E5b.2, once at start: `wake` (any task, no lock held) is called after a
 * lease is granted, so the GUI applies it without waiting for a deadline.
 * NULL disables it. */
void roundie_elf_power4_set_gui_wake(void (*wake)(void));
/* GUI task: user input (touch, button) restarts the lease cap; actions
 * (ROUNDIE_ELF_USER_*) revoke the matching leases for the instance. */
void roundie_elf_power4_user(int64_t now_us, uint32_t actions);

typedef struct {
    uint16_t width;  /* logical pixels */
    uint16_t height;
    bool round;
    bool emissive;
    bool brightness; /* the screen reports a brightness */
} roundie_elf_display_config_t;

/* Once at boot, before any application; the service is ABSENT without it. */
void roundie_elf_display4_configure(const roundie_elf_display_config_t *config);
/* GUI task, whenever the applied screen changes: on, percent (ignored when
 * off), and whether a keep-on or brightness lease shaped it. */
void roundie_elf_display4_set(bool on, uint8_t brightness, bool kept_on, bool leased_brightness);
