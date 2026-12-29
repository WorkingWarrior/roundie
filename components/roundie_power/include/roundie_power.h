#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Hardware-independent PowerManager policy (REP §17). The GUI task owns one
 * roundie_power_t; the system worker evaluates light-sleep admission. No
 * locks, allocation, logging or IDF calls. POWER_OFF is not represented: the
 * documented PWR latch has no MCU control, and deep sleep is not offered. */

typedef enum {
    ROUNDIE_POWER_ACTIVE,
    ROUNDIE_POWER_SCREEN_OFF,
    ROUNDIE_POWER_LIGHT_SLEEP,
} roundie_power_state_t;

typedef enum {
    ROUNDIE_POWER_NO_ACTION,
    ROUNDIE_POWER_TURN_SCREEN_OFF,
    ROUNDIE_POWER_TURN_SCREEN_ON,
    ROUNDIE_POWER_TOGGLE_MENU,
} roundie_power_action_t;

typedef enum {
    ROUNDIE_POWER_ALLOWED,
    ROUNDIE_POWER_REFUSED_SAFE_MODE,
    ROUNDIE_POWER_REFUSED_NOT_STABLE,
    ROUNDIE_POWER_REFUSED_OTA,
    ROUNDIE_POWER_REFUSED_APP,
    ROUNDIE_POWER_REFUSED_WAKE_SOURCE,
    ROUNDIE_POWER_REFUSED_INHIBITED,   /* an inhibitor (roundie_power_inhibit.h) is held */
    ROUNDIE_POWER_REFUSED_BUSY,        /* another suspend or resume is in progress */
    ROUNDIE_POWER_REFUSED_UNSUPPORTED, /* deep sleep: not validated on this board (M8-B) */
    ROUNDIE_POWER_REFUSED_STORAGE,     /* io_worker did not park within its bounded wait */
} roundie_power_refusal_t;

/* System conditions sampled by the worker immediately before sleeping. */
typedef struct {
    bool safe;
    bool stable;
    bool ota_idle;
    bool runtime_busy;
    bool wake_source_active;
    bool inhibited; /* a CPU_AWAKE inhibitor is held */
} roundie_power_conditions_t;

#define ROUNDIE_POWER_DEBOUNCE_US 30000
#define ROUNDIE_POWER_WAKE_TOUCH_WINDOW_US 500000

typedef struct {
    roundie_power_state_t state;
    roundie_power_action_t pending;
    int64_t last_activity_us;
    uint32_t screen_timeout_ms;
    /* The touch that woke the screen is withheld from LVGL until release.
     * After a sleep wake the press may not have been read yet: the hold
     * lasts until a seen press is released, or until the window passes
     * without a press (a BOOT or timer wake). */
    bool touch_held;
    bool touch_seen;
    int64_t touch_hold_until_us;
    /* Debounced BOOT level, the latest raw sample and when it last changed. */
    bool button_low;
    bool button_sample;
    int64_t button_changed_us;
    /* A press counts only after a release; a press that woke the device
     * must not also open the menu. */
    bool button_armed;
    /* keep_display held at the last tick: the timeout restarts when it ends
     * (the first tick without it), however long the GUI slept meanwhile. */
    bool display_kept;
} roundie_power_t;

/* screen_timeout_ms 0 disables automatic screen off. */
void roundie_power_init(roundie_power_t *power, uint32_t screen_timeout_ms, int64_t now_us);
/* Touch read callback. Returns whether LVGL may receive this sample. */
bool roundie_power_touch(roundie_power_t *power, int64_t now_us, bool pressed);
/* Once per GUI iteration, after touch. keep_display postpones the timeout.
 * Returns at most one action; the caller applies it to the panel or menu. */
roundie_power_action_t roundie_power_tick(roundie_power_t *power, int64_t now_us,
    bool button_low, bool keep_display);
/* E5b.1: the latest time roundie_power_tick() must run again without new
 * input or a change of keep_display (INT64_MAX: none), so the GUI can sleep
 * until then: a pending action (now), the BOOT debounce, the screen timeout.
 * A BOOT edge, a touch or a keep_display change must wake the GUI earlier. */
int64_t roundie_power_next_deadline(const roundie_power_t *power, int64_t now_us, bool keep_display);
/* Explicit screen-off request (menu or diagnostics), not subject to keep_display. */
void roundie_power_screen_off(roundie_power_t *power);
void roundie_power_screen_on(roundie_power_t *power, int64_t now_us);
void roundie_power_sleep_entered(roundie_power_t *power);
/* user_wake: a touch or BOOT woke the device. A timer wake keeps the screen off. */
void roundie_power_woke(roundie_power_t *power, int64_t now_us, bool user_wake);

roundie_power_refusal_t roundie_power_sleep_refusal(const roundie_power_conditions_t *conditions);
/* The sleep's timer: `limit_s` seconds (0: none), brought forward to a
 * deadline due in `due_us` (negative: none). At least 1 s for a due one.
 * *for_deadline: the timer wake is the deadline's, not the limit's. 0: no
 * timer. With `has_reference` (a clock to correct the sleep against after the
 * wake) a deadline wake is early by 2 s or 2 % of the wait, whichever is more:
 * the sleep clock may run slow, and the rest is waited awake. */
uint64_t roundie_power_sleep_timer_us(uint32_t limit_s, int64_t due_us, bool has_reference, bool *for_deadline);
/* The sleep clock's error: `measured_us` elapsed on it while the reference
 * clock counted `reference_us`. Positive: it ran fast. 0 below 200 ms (the
 * reference's own resolution) and for a difference above 5 % + 2 s, which is
 * not drift (a clock was set meanwhile). */
int64_t roundie_power_sleep_error_us(int64_t reference_us, int64_t measured_us);
const char *roundie_power_state_name(roundie_power_state_t state);
const char *roundie_power_refusal_name(roundie_power_refusal_t refusal);
