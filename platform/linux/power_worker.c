/* System worker half of the power manager on the Linux desktop
 * (docs/roundie-core.md, M2). The GUI half is the firmware's own
 * main/power_gui.c. Light sleep is emulated: the GUI parks as on the board,
 * then the worker "sleeps" until the BOOT key or the touch panel wakes it, or
 * the sleep safety timer ends it, which keeps the screen off as a pure timer
 * wake does on the board. Restart is a planned software reset of the virtual
 * hardware (vhw.h), which restarts the desktop process. USB storage mode and
 * Safe Mode do not exist on the desktop and are refused with a message in the
 * power menu. */

#include <stdio.h>
#include "clock.h"
#include "power_manager.h"
#include "power_shared.h"
#include "recovery_diagnostics.h"
#include "roundie_platform.h"
#include "vhw.h"

/* As on the board: touch INT must be high within a second after the GUI parked. */
#define WAKE_SOURCE_WAIT_US 1000000

/* Worker thread only. */
static bool sleeping;
static int64_t sleep_started_us;

/* The desktop has no Safe Mode. */
bool roundie_recovery_active(void)
{
    return false;
}

static void report(const char *message)
{
    roundie_lock(&roundie_power_shared.lock);
    snprintf(roundie_power_shared.message, sizeof(roundie_power_shared.message), "%s", message);
    roundie_power_shared.message_serial++;
    roundie_unlock(&roundie_power_shared.lock);
}

static void finish_sleep(bool user_wake, roundie_power_refusal_t refusal, esp_err_t error, int64_t slept_us)
{
    roundie_lock(&roundie_power_shared.lock);
    roundie_power_shared.phase = SLEEP_RESUMED;
    roundie_power_shared.user_wake = user_wake;
    roundie_power_shared.refusal = refusal;
    roundie_power_shared.sleep_error = error;
    if (error == ESP_OK) {
        roundie_power_shared.sleeps++;
        roundie_power_shared.last_sleep_us = slept_us;
    }
    roundie_unlock(&roundie_power_shared.lock);
}

static void power_worker_step(int64_t now_us)
{
    roundie_lock(&roundie_power_shared.lock);
    roundie_board_t *board = roundie_power_shared.board;
    sleep_phase_t phase = roundie_power_shared.phase;
    uint32_t limit_s = roundie_power_shared.sleep_limit_s;
    int64_t parked_at_us = roundie_power_shared.parked_at_us;
    command_t command = roundie_power_shared.command;
    roundie_power_shared.command = COMMAND_NONE;
    roundie_unlock(&roundie_power_shared.lock);
    if (board == NULL) {
        return;
    }
    if (command == COMMAND_RESTART) {
        /* main/power_manager.c first parks the home application; the
         * desktop's process restart ends any application at once. */
        fprintf(stderr, "roundie-desktop: power menu restart: planned software reset\n");
        vhw_request_reset(ROUNDIE_DESKTOP_RESET_SW);
    } else if (command != COMMAND_NONE) {
        report("Niedostępne na komputerze");
        fprintf(stderr, "roundie-desktop: power menu %s refused: not available on the desktop\n",
                command == COMMAND_STORAGE ? "USB storage" : "Safe Mode");
    }
    if (phase == SLEEP_REQUESTED) {
        /* The desktop runtime never runs an application (D6), so no
         * condition of the board's admission check can refuse. */
        roundie_lock(&roundie_power_shared.lock);
        uint32_t inhibited = roundie_power_inhibit_active(&roundie_power_shared.inhibitors);
        roundie_unlock(&roundie_power_shared.lock);
        const roundie_power_conditions_t conditions = {
            .stable = true,
            .ota_idle = true,
            .inhibited = (inhibited & ROUNDIE_POWER_INHIBIT_CPU_AWAKE) != 0U,
        };
        roundie_power_refusal_t refusal = roundie_power_sleep_refusal(&conditions);
        roundie_lock(&roundie_power_shared.lock);
        roundie_power_shared.refusal = refusal;
        roundie_power_shared.phase = refusal == ROUNDIE_POWER_ALLOWED ? SLEEP_PARK : SLEEP_IDLE;
        if (refusal != ROUNDIE_POWER_ALLOWED) {
            roundie_pm_cancel(&roundie_power_shared.pm, refusal, now_us);
        }
        roundie_unlock(&roundie_power_shared.lock);
        if (refusal != ROUNDIE_POWER_ALLOWED) {
            fprintf(stderr, "roundie-desktop: sleep refused: %s\n", roundie_power_refusal_name(refusal));
        }
        return;
    }
    if (phase != SLEEP_PARKED) {
        return;
    }
    bool wake_source = roundie_board_wake_source_active(board);
    if (!sleeping) {
        if (wake_source && now_us - parked_at_us < WAKE_SOURCE_WAIT_US) {
            return;
        }
        roundie_lock(&roundie_power_shared.lock);
        bool inhibited = (roundie_power_inhibit_active(&roundie_power_shared.inhibitors) &
                          ROUNDIE_POWER_INHIBIT_CPU_AWAKE) != 0U;
        roundie_unlock(&roundie_power_shared.lock);
        if (wake_source || inhibited) {
            roundie_power_refusal_t refusal = wake_source ? ROUNDIE_POWER_REFUSED_WAKE_SOURCE :
                ROUNDIE_POWER_REFUSED_INHIBITED;
            fprintf(stderr, "roundie-desktop: sleep aborted: %s\n", roundie_power_refusal_name(refusal));
            roundie_lock(&roundie_power_shared.lock);
            roundie_pm_cancel(&roundie_power_shared.pm, refusal, now_us);
            roundie_unlock(&roundie_power_shared.lock);
            finish_sleep(true, refusal, ESP_ERR_INVALID_STATE, 0);
            return;
        }
        sleeping = true;
        sleep_started_us = now_us;
        roundie_lock(&roundie_power_shared.lock);
        roundie_pm_entered(&roundie_power_shared.pm, now_us);
        roundie_unlock(&roundie_power_shared.lock);
        roundie_desktop_clock_sleep_enter();
        vhw_set_sleeping(true, now_us);
        fprintf(stderr, "roundie-desktop: light sleep (emulated), safety timer %u s\n", (unsigned)limit_s);
        return;
    }
    bool timer = limit_s > 0 && now_us - sleep_started_us >= (int64_t)limit_s * 1000000;
    if (!wake_source && !timer) {
        return;
    }
    sleeping = false;
    int64_t slept_us = now_us - sleep_started_us;
    roundie_desktop_clock_sleep_exit();
    vhw_set_sleeping(false, now_us);
    fprintf(stderr, "roundie-desktop: woke after %lld ms by %s\n", (long long)(slept_us / 1000),
            wake_source ? "BOOT or touch" : "the safety timer");
    roundie_lock(&roundie_power_shared.lock);
    /* Cause bits as on the board: GPIO (BOOT or touch) or the timer. */
    roundie_pm_woke(&roundie_power_shared.pm, wake_source ? 0x80U : 0x10U, wake_source, false, slept_us, now_us);
    roundie_unlock(&roundie_power_shared.lock);
    finish_sleep(wake_source, ROUNDIE_POWER_ALLOWED, ESP_OK, slept_us);
}

bool roundie_power_worker_poll(int64_t now_us)
{
    power_worker_step(now_us);
    roundie_lock(&roundie_power_shared.lock);
    sleep_phase_t phase = roundie_power_shared.phase;
    bool active = roundie_power_shared.command != COMMAND_NONE || phase == SLEEP_REQUESTED ||
                  phase == SLEEP_PARK || phase == SLEEP_PARKED;
    roundie_unlock(&roundie_power_shared.lock);
    return active;
}
