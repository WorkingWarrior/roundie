/* Actual PowerManager policy: screen timeout, wake touch, BOOT debounce and
 * light-sleep admission. Pure C, no IDF. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "roundie_power.h"

#define MS INT64_C(1000)

static roundie_power_action_t hold_button(roundie_power_t *power, int64_t *now, bool low)
{
    roundie_power_action_t last = ROUNDIE_POWER_NO_ACTION;
    for (int step = 0; step < 6; step++) {
        roundie_power_action_t action = roundie_power_tick(power, *now, low, false);
        if (action != ROUNDIE_POWER_NO_ACTION) {
            assert(last == ROUNDIE_POWER_NO_ACTION);
            last = action;
        }
        *now += 10 * MS;
    }
    return last;
}

static void timeout_and_touch_wake(void)
{
    roundie_power_t power;
    int64_t now = 1000 * MS;
    roundie_power_init(&power, 30000, now);
    assert(roundie_power_tick(&power, now + 29999 * MS, false, false) == ROUNDIE_POWER_NO_ACTION);
    /* Touch is activity and is delivered while active. */
    assert(roundie_power_touch(&power, now + 20000 * MS, true));
    assert(roundie_power_touch(&power, now + 20100 * MS, false));
    assert(roundie_power_tick(&power, now + 49000 * MS, false, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_tick(&power, now + 50100 * MS, false, false) == ROUNDIE_POWER_TURN_SCREEN_OFF);
    assert(power.state == ROUNDIE_POWER_SCREEN_OFF);
    assert(roundie_power_tick(&power, now + 90000 * MS, false, false) == ROUNDIE_POWER_NO_ACTION);
    /* Releases while dark are not delivered. The waking press and its whole
     * contact are withheld, then normal delivery resumes. */
    assert(!roundie_power_touch(&power, now + 91000 * MS, false));
    assert(!roundie_power_touch(&power, now + 92000 * MS, true));
    assert(power.state == ROUNDIE_POWER_ACTIVE);
    assert(roundie_power_tick(&power, now + 92010 * MS, false, false) == ROUNDIE_POWER_TURN_SCREEN_ON);
    assert(!roundie_power_touch(&power, now + 92100 * MS, true));
    assert(!roundie_power_touch(&power, now + 92200 * MS, false));
    assert(roundie_power_touch(&power, now + 92300 * MS, true));
    puts("timeout and touch wake: PASS");
}

static void keep_display_and_disabled_timeout(void)
{
    roundie_power_t power;
    roundie_power_init(&power, 30000, 0);
    assert(roundie_power_tick(&power, 60000 * MS, false, true) == ROUNDIE_POWER_NO_ACTION);
    /* The timeout restarts when the inhibiting condition ends: at the first
     * tick without it, however long the GUI slept while it held (E5b.1). */
    assert(roundie_power_tick(&power, 89000 * MS, false, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_tick(&power, 118999 * MS, false, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_tick(&power, 119000 * MS, false, false) == ROUNDIE_POWER_TURN_SCREEN_OFF);

    roundie_power_init(&power, 0, 0);
    assert(roundie_power_tick(&power, 3600000 * MS, false, false) == ROUNDIE_POWER_NO_ACTION);
    /* An explicit request is honoured even when the timeout is disabled. */
    roundie_power_screen_off(&power);
    assert(roundie_power_tick(&power, 3600001 * MS, false, true) == ROUNDIE_POWER_TURN_SCREEN_OFF);
    roundie_power_screen_on(&power, 3600002 * MS);
    assert(roundie_power_tick(&power, 3600003 * MS, false, false) == ROUNDIE_POWER_TURN_SCREEN_ON);
    puts("keep display and disabled timeout: PASS");
}

static void boot_button(void)
{
    roundie_power_t power;
    int64_t now = 0;
    roundie_power_init(&power, 30000, now);
    /* A 10 ms glitch is shorter than the debounce and does nothing. */
    assert(roundie_power_tick(&power, now, true, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_tick(&power, now + 10 * MS, false, false) == ROUNDIE_POWER_NO_ACTION);
    now += 100 * MS;
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    /* Press opens the menu once; holding does not repeat. */
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TOGGLE_MENU);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_NO_ACTION);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TOGGLE_MENU);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    /* While dark the press only turns the screen on. */
    roundie_power_screen_off(&power);
    assert(roundie_power_tick(&power, now, false, false) == ROUNDIE_POWER_TURN_SCREEN_OFF);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TURN_SCREEN_ON);
    assert(power.state == ROUNDIE_POWER_ACTIVE);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    puts("BOOT button: PASS");
}

static void sleep_and_wake(void)
{
    roundie_power_t power;
    int64_t now = 0;
    roundie_power_init(&power, 30000, now);
    roundie_power_sleep_entered(&power);
    assert(!roundie_power_touch(&power, now, true));
    assert(roundie_power_tick(&power, now, true, false) == ROUNDIE_POWER_NO_ACTION);

    /* BOOT woke the device and is still held: no menu until released. */
    roundie_power_woke(&power, now, true);
    assert(power.state == ROUNDIE_POWER_ACTIVE);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_NO_ACTION);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TOGGLE_MENU);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    /* A touch woke the device, BOOT is up: the first press opens the menu. */
    roundie_power_sleep_entered(&power);
    roundie_power_woke(&power, now, true);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TOGGLE_MENU);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    /* The waking touch is withheld until release. */
    roundie_power_sleep_entered(&power);
    roundie_power_woke(&power, now, true);
    assert(!roundie_power_touch(&power, now, true));
    assert(!roundie_power_touch(&power, now + 50 * MS, false));
    assert(roundie_power_touch(&power, now + 60 * MS, true));
    /* The waking press is read late: releases before it do not end the hold. */
    roundie_power_sleep_entered(&power);
    roundie_power_woke(&power, now, true);
    assert(!roundie_power_touch(&power, now + 20 * MS, false));
    assert(!roundie_power_touch(&power, now + 80 * MS, true));
    assert(!roundie_power_touch(&power, now + 900 * MS, true));
    assert(!roundie_power_touch(&power, now + 950 * MS, false));
    assert(roundie_power_touch(&power, now + 960 * MS, true));
    /* A BOOT wake with no touch: the hold lapses after the window. */
    roundie_power_sleep_entered(&power);
    roundie_power_woke(&power, now, true);
    assert(!roundie_power_touch(&power, now + 100 * MS, false));
    assert(!roundie_power_touch(&power, now + 499 * MS, false));
    assert(!roundie_power_touch(&power, now + 500 * MS, false));
    assert(roundie_power_touch(&power, now + 510 * MS, true));

    /* A timer wake leaves the screen off; the next touch turns it on. */
    roundie_power_sleep_entered(&power);
    roundie_power_woke(&power, now, false);
    assert(power.state == ROUNDIE_POWER_SCREEN_OFF);
    assert(!roundie_power_touch(&power, now + 10 * MS, true));
    assert(roundie_power_tick(&power, now + 20 * MS, false, false) == ROUNDIE_POWER_TURN_SCREEN_ON);
    /* M8-B regression (found in the VHL): after a timer wake, with BOOT
     * released, the first BOOT press turns the screen on; before the fix it
     * only armed the button and a second press was needed. */
    roundie_power_sleep_entered(&power);
    roundie_power_woke(&power, now, false);
    assert(power.state == ROUNDIE_POWER_SCREEN_OFF);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TURN_SCREEN_ON);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    /* The same when the GUI parked before it saw BOOT's release: the press
     * that turned the screen on was still the debounced level at sleep. */
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TOGGLE_MENU);
    roundie_power_sleep_entered(&power);
    roundie_power_woke(&power, now, false);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    assert(hold_button(&power, &now, true) == ROUNDIE_POWER_TURN_SCREEN_ON);
    assert(hold_button(&power, &now, false) == ROUNDIE_POWER_NO_ACTION);
    puts("sleep and wake: PASS");
}

static void sleep_admission(void)
{
    roundie_power_conditions_t ready = {
        .safe = false, .stable = true, .ota_idle = true,
        .runtime_busy = false, .wake_source_active = false,
    };
    assert(roundie_power_sleep_refusal(&ready) == ROUNDIE_POWER_ALLOWED);
    roundie_power_conditions_t c = ready;
    c.safe = true;
    c.stable = false;
    assert(roundie_power_sleep_refusal(&c) == ROUNDIE_POWER_REFUSED_SAFE_MODE);
    c = ready;
    c.stable = false;
    assert(roundie_power_sleep_refusal(&c) == ROUNDIE_POWER_REFUSED_NOT_STABLE);
    c = ready;
    c.ota_idle = false;
    assert(roundie_power_sleep_refusal(&c) == ROUNDIE_POWER_REFUSED_OTA);
    c = ready;
    c.runtime_busy = true;
    assert(roundie_power_sleep_refusal(&c) == ROUNDIE_POWER_REFUSED_APP);
    c = ready;
    c.wake_source_active = true;
    assert(roundie_power_sleep_refusal(&c) == ROUNDIE_POWER_REFUSED_WAKE_SOURCE);
    for (int refusal = ROUNDIE_POWER_ALLOWED; refusal <= ROUNDIE_POWER_REFUSED_WAKE_SOURCE; refusal++) {
        assert(roundie_power_refusal_name((roundie_power_refusal_t)refusal)[0] != 'u');
    }
    puts("sleep admission: PASS");
}

/* E5b.1: the GUI sleeps until this deadline; every action the tick would
 * take without new input must fall due at it, and none before it. */
static void next_deadline(void)
{
    roundie_power_t power;
    int64_t now = 1000 * MS;
    roundie_power_init(&power, 30000, now);
    int64_t deadline = roundie_power_next_deadline(&power, now, false);
    assert(deadline == now + 30000 * MS);
    assert(roundie_power_tick(&power, deadline - 1, false, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_tick(&power, deadline, false, false) == ROUNDIE_POWER_TURN_SCREEN_OFF);
    /* Screen off: nothing falls due without input. */
    assert(roundie_power_next_deadline(&power, deadline, false) == INT64_MAX);

    /* BOOT: an edge recorded by a tick falls due at the end of the debounce. */
    roundie_power_init(&power, 30000, now);
    assert(roundie_power_tick(&power, now, true, false) == ROUNDIE_POWER_NO_ACTION);
    deadline = roundie_power_next_deadline(&power, now, false);
    assert(deadline == now + ROUNDIE_POWER_DEBOUNCE_US);
    assert(roundie_power_tick(&power, deadline - 1, true, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_tick(&power, deadline, true, false) == ROUNDIE_POWER_TOGGLE_MENU);
    /* Held: no deadline but the timeout (the press was activity). */
    assert(roundie_power_next_deadline(&power, deadline, false) == deadline + 30000 * MS);
    /* A bounce shorter than the debounce: the release edge, then low again. */
    int64_t at = deadline + 100 * MS;
    assert(roundie_power_tick(&power, at, false, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_next_deadline(&power, at, false) == at + ROUNDIE_POWER_DEBOUNCE_US);
    assert(roundie_power_tick(&power, at + 5 * MS, true, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_next_deadline(&power, at + 5 * MS, false) == deadline + 30000 * MS);
    assert(roundie_power_tick(&power, at + 50 * MS, true, false) == ROUNDIE_POWER_NO_ACTION);

    /* A pending action falls due at once. */
    roundie_power_screen_off(&power);
    assert(roundie_power_next_deadline(&power, at + 60 * MS, false) == at + 60 * MS);
    assert(roundie_power_tick(&power, at + 60 * MS, true, false) == ROUNDIE_POWER_TURN_SCREEN_OFF);

    /* keep_display: none while it holds; its start and its end fall due at
     * once; the timeout then counts from the end. */
    roundie_power_init(&power, 30000, now);
    assert(roundie_power_next_deadline(&power, now + MS, true) == now + MS);
    assert(roundie_power_tick(&power, now + MS, false, true) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_next_deadline(&power, now + MS, true) == INT64_MAX);
    int64_t ended = now + 600000 * MS;
    assert(roundie_power_next_deadline(&power, ended, false) == ended);
    assert(roundie_power_tick(&power, ended, false, false) == ROUNDIE_POWER_NO_ACTION);
    assert(roundie_power_next_deadline(&power, ended, false) == ended + 30000 * MS);

    /* Disabled timeout and light sleep: none. */
    roundie_power_init(&power, 0, now);
    assert(roundie_power_next_deadline(&power, now, false) == INT64_MAX);
    roundie_power_init(&power, 30000, now);
    roundie_power_sleep_entered(&power);
    assert(roundie_power_next_deadline(&power, now, false) == INT64_MAX);
    puts("next deadline: PASS");
}

static void sleep_timer(void)
{
    bool deadline = true;
    assert(roundie_power_sleep_timer_us(300, -1, false, &deadline) == 300000000U && !deadline);
    assert(roundie_power_sleep_timer_us(0, -1, false, &deadline) == 0 && !deadline);
    assert(roundie_power_sleep_timer_us(300, 80000000, false, &deadline) == 80000000U && deadline);
    assert(roundie_power_sleep_timer_us(0, 80000000, false, &deadline) == 80000000U && deadline);
    assert(roundie_power_sleep_timer_us(60, 80000000, false, &deadline) == 60000000U && !deadline);
    assert(roundie_power_sleep_timer_us(60, 60000000, false, &deadline) == 60000000U && !deadline);
    assert(roundie_power_sleep_timer_us(300, 0, false, &deadline) == 1000000U && deadline); /* overdue */
    assert(roundie_power_sleep_timer_us(300, 500, false, &deadline) == 1000000U && deadline);
    /* With a reference clock: early by 2 s, or 2 % of a long wait. */
    assert(roundie_power_sleep_timer_us(300, 80000000, true, &deadline) == 78000000U && deadline);
    assert(roundie_power_sleep_timer_us(3600, 1500000000, true, &deadline) == 1470000000U && deadline);
    assert(roundie_power_sleep_timer_us(300, 2500000, true, &deadline) == 1000000U && deadline);
    assert(roundie_power_sleep_timer_us(60, 80000000, true, &deadline) == 60000000U && !deadline);
    /* The run of 2026-12-29: the clock counted 1477.5 s in about 1468.5 s. */
    assert(roundie_power_sleep_error_us(1468500000, 1477500000) == 9000000);
    assert(roundie_power_sleep_error_us(1000000000, 994000000) == -6000000);
    assert(roundie_power_sleep_error_us(60000000, 60150000) == 0);
    assert(roundie_power_sleep_error_us(60000000, 70000000) == 0); /* not drift */
    assert(roundie_power_sleep_error_us(-1, 5000000) == 0);
    puts("sleep timer: PASS");
}

int main(void)
{
    sleep_timer();
    next_deadline();
    timeout_and_touch_wake();
    keep_display_and_disabled_timeout();
    boot_button();
    sleep_and_wake();
    sleep_admission();
    return 0;
}
