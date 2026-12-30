#include "power_manager.h"
#include "restart.h"
#include "roundie_clock_port.h"
#include "roundie_rtc_time.h"
#include "roundie_elf_deadline.h"
#include "roundie_storage_mode.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_AUDIO
#include "roundie_audio.h"
#endif
#if CONFIG_ROUNDIE_POWER

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "recovery_diagnostics.h"
#include "roundie_ota.h"
#include "roundie_power.h"
#include "roundie_transition.h"
#include "power_shared.h"
#if CONFIG_ROUNDIE_NETWORK
#include "roundie_network.h"
#endif
#if CONFIG_ROUNDIE_APP_RUNTIME
#include "app_runtime.h"
#include "roundie_elf.h"
#include "roundie_launcher.h"
#endif
#include "io_worker.h"
#if CONFIG_ROUNDIE_DEV_POWER
#include "driver/usb_serial_jtag.h"
#endif

static const char *TAG = "power";

/* System worker half of the power manager: admission, light sleep, restarts
 * and the RW1 development commands. The GUI half is power_gui.c. */

/* Step deadlines of a system transition (roundie_transition.h). */
#define APP_STEP_MS 3000 /* unloading the home application */
#define GUI_STEP_MS 10000 /* DMA idle and the finger off the panel */
#define NETWORK_STEP_MS 3000 /* the radio's driver removed */
/* Touch INT must be high within a second after the GUI parked. */
#define WAKE_STEP_MS 1000

/* Worker only: the one transition in progress. */
static roundie_transition_t transition;
static command_t transition_command; /* COMMAND_NONE: light sleep */
static roundie_power_refusal_t step_refusal; /* why a sleep step did not pass */
static uint32_t io_park_epoch;
static bool slept; /* this sleep transition reached esp_light_sleep_start() */

static void report(const char *message)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    snprintf(roundie_power_shared.message, sizeof(roundie_power_shared.message), "%s", message);
    roundie_power_shared.message_serial++;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
}


static bool ota_idle(void)
{
    roundie_ota_status_t ota;
    roundie_ota_status(&ota);
    return ota.initialized && ota.running.state == ESP_OTA_IMG_VALID && ota.phase == ROUNDIE_OTA_IDLE;
}

static bool runtime_busy(void)
{
#if CONFIG_ROUNDIE_APP_RUNTIME
    return roundie_app_runtime_busy();
#else
    return false;
#endif
}

static bool audio_busy(void)
{
#if CONFIG_ROUNDIE_AUDIO
    /* A recording closes after its application unloads: not asleep before. */
    return roundie_audio_busy() || roundie_audio_capture_active();
#else
    return false;
#endif
}

static roundie_power_refusal_t sleep_refusal(roundie_board_t *board, bool check_wake_source)
{
    roundie_boot_status_t boot;
    roundie_boot_status(&boot);
    portENTER_CRITICAL(&roundie_power_shared.lock);
    uint32_t inhibited = roundie_power_inhibit_active(&roundie_power_shared.inhibitors);
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    roundie_power_conditions_t conditions = {
        .safe = boot.safe,
        .stable = boot.stage == ROUNDIE_BOOT_STABLE,
        .ota_idle = ota_idle(),
        .runtime_busy = runtime_busy() || roundie_storage_mode_active() || audio_busy(), /* USB would drop; audio would cut */
        .wake_source_active = check_wake_source && roundie_board_wake_source_active(board),
        .inhibited = (inhibited & ROUNDIE_POWER_INHIBIT_CPU_AWAKE) != 0U,
    };
    return roundie_power_sleep_refusal(&conditions);
}

static bool runtime_blocks_restart(void)
{
#if CONFIG_ROUNDIE_APP_RUNTIME
    return roundie_app_runtime_blocks_restart();
#else
    return false;
#endif
}

static void restart(bool safe)
{
    if (runtime_blocks_restart()) {
        report("Zamknij aplikację");
        return;
    }
    /* Not ota_idle(): a pending activation needs this restart. */
    if (roundie_recovery_active() || !roundie_recovery_restart_allowed()) {
        report("Zajęty: trwa aktualizacja");
        return;
    }
    /* A Safe Mode latch would make the newly activated image unconfirmable and
     * roll it back (ota_diagnostics.c refuses ACTIVATE for the same reason). */
    if (safe && !ota_idle()) {
        report("Zajęty: trwa aktualizacja");
        return;
    }
    /* A change that cannot be stored refuses once; asking again restarts. */
    static bool restart_unsaved;
    if (!roundie_restart_flush() && !restart_unsaved) {
        restart_unsaved = true;
        report("Ponów, aby zrestartować bez zapisu");
        return;
    }
    if (safe) {
        /* Same persistent request as RS1 REQUEST on an idle runtime. */
        roundie_boot_enter_safe(ROUNDIE_SAFE_REQUEST);
        if (!roundie_boot_persistence_sync()) {
            report("Nie zapisano trybu awaryjnego");
            return;
        }
    }
    ESP_LOGI(TAG, "Power menu %s", safe ? "Safe Mode restart" : "restart");
    roundie_boot_planned_restart();
    vTaskDelay(pdMS_TO_TICKS(100));
    roundie_restart_planned();
}

/* Same planned restart as above, into USB storage mode: the one-shot request
 * is kept in RTC memory and read first thing after the restart. The caller has
 * already parked the home application. */
static const char *storage_refusal_text(roundie_storage_refusal_t refusal)
{
    switch (refusal) {
    case ROUNDIE_STORAGE_ALLOWED:
        return "";
    case ROUNDIE_STORAGE_REFUSED_ACTIVE:
        return "już włączony";
    case ROUNDIE_STORAGE_REFUSED_SAFE_MODE:
        return "tryb awaryjny";
    case ROUNDIE_STORAGE_REFUSED_NOT_STABLE:
        return "poczekaj chwilę";
    case ROUNDIE_STORAGE_REFUSED_OTA:
        return "trwa aktualizacja";
    case ROUNDIE_STORAGE_REFUSED_UNCONFIRMED:
        return "wersja niepotwierdzona";
    case ROUNDIE_STORAGE_REFUSED_APP:
        return "zamknij aplikację";
    }
    return "odmowa";
}

static void enter_storage_mode(void)
{
    roundie_boot_status_t boot;
    roundie_boot_status(&boot);
    roundie_ota_status_t ota;
    roundie_ota_status(&ota);
    const roundie_storage_conditions_t conditions = {
        .storage_mode = roundie_storage_mode_active(),
        .safe = boot.safe,
        .stable = boot.stage == ROUNDIE_BOOT_STABLE,
        .ota_idle = ota.initialized && ota.phase == ROUNDIE_OTA_IDLE,
        .image_valid = ota.initialized && ota.running.state == ESP_OTA_IMG_VALID,
        .app_busy = runtime_blocks_restart(),
    };
    roundie_storage_refusal_t refusal = roundie_storage_mode_refusal(&conditions);
    if (refusal != ROUNDIE_STORAGE_ALLOWED || !roundie_recovery_restart_allowed()) {
        char message[40];
        snprintf(message, sizeof(message), "Pamięć USB: %s",
                 refusal != ROUNDIE_STORAGE_ALLOWED ? storage_refusal_text(refusal) : "trwa aktualizacja");
        report(message);
        ESP_LOGW(TAG, "Storage mode refused: %s", message);
        return;
    }
    roundie_storage_mode_request(esp_app_get_description()->app_elf_sha256);
    ESP_LOGI(TAG, "Power menu: restart into USB storage mode");
    roundie_boot_planned_restart();
    vTaskDelay(pdMS_TO_TICKS(100));
    roundie_restart_planned();
}

/* Light sleep and the menu restarts need an idle runtime. The launcher's
 * foreground application, home or not, is ended through its normal lifecycle;
 * home is launched again afterwards. An application that does not unload within
 * APP_STEP_MS, or was not started by the launcher, still refuses. */
static bool park_home(void)
{
#if CONFIG_ROUNDIE_APP_RUNTIME
    return roundie_launcher_park_home() == ESP_OK;
#else
    return false;
#endif
}

static void resume_home(void)
{
#if CONFIG_ROUNDIE_APP_RUNTIME
    roundie_launcher_resume_home();
#endif
}

static void sleep_result(bool user_wake, roundie_power_refusal_t refusal, esp_err_t error)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_shared.user_wake = user_wake;
    roundie_power_shared.refusal = refusal;
    roundie_power_shared.sleep_error = error;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
}

/* The battery-backed RTC as the reference for the sleep clock: reads it at the
 * change of a second (its resolution) together with the system time. False on
 * a board without one or with an invalid one. At most about 1 s. */
static bool reference_edge(roundie_board_t *board, int64_t *rtc_s, int64_t *system_us)
{
    roundie_rtc_sample_t sample;
    int64_t first = 0;
    for (unsigned attempt = 0; attempt < 120U; attempt++) {
        roundie_board_rtc_read(board, &sample);
        int64_t seconds = 0;
        if (sample.state != ROUNDIE_SENSOR_VALID || sample.oscillator_stopped ||
            !roundie_rtc_unix_seconds(&sample.time, &seconds)) {
            return false;
        }
        if (attempt == 0) {
            first = seconds;
        } else if (seconds != first) {
            *rtc_s = seconds;
            *system_us = roundie_clock_port_wall_us();
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

static void wake_tasks(bool worker);

static void light_sleep(roundie_board_t *board, uint32_t limit_s)
{
    ESP_LOGI(TAG, "Entering light sleep; USB Serial/JTAG is unavailable until wake");
#if CONFIG_ROUNDIE_APP_RUNTIME
    /* Before the sleep: the executor rechecks its stack guard before any
     * native code runs after it (M9.1 fail closed, M8-B). */
    roundie_elf_guard_recheck();
#endif
    esp_err_t error = roundie_board_wake_arm(board);
    /* Every sleep (menu, safety, diagnostics) wakes by the next armed deadline
     * or alarm: a timer wake keeps the screen off, and the notification turns
     * it on (section 12.11). At least 1 s, for one that is already due. */
    int64_t rtc_before = 0;
    int64_t system_before = 0;
    bool has_reference = reference_edge(board, &rtc_before, &system_before);
    bool for_deadline = false;
    uint64_t timer_us = roundie_power_sleep_timer_us(limit_s, roundie_elf_deadline4_until_us(), has_reference,
                                                     &for_deadline);
    if (error == ESP_OK && timer_us > 0) {
        error = esp_sleep_enable_timer_wakeup(timer_us);
    }
    int64_t started_us = esp_timer_get_time();
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_pm_entered(&roundie_power_shared.pm, started_us);
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (error == ESP_OK) {
        error = esp_light_sleep_start();
    }
    int64_t slept_us = esp_timer_get_time() - started_us;
    uint32_t causes = esp_sleep_get_wakeup_causes();
    if (timer_us > 0) {
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    }
    roundie_board_wake_disarm(board);
    /* Only a pure timer wake keeps the screen off; a failure shows it. */
    bool timer_only = causes == (1U << ESP_SLEEP_WAKEUP_TIMER);
    bool user_wake = error != ESP_OK || !timer_only;
    /* A wake for a deadline or alarm, not a technical one (the safety limit). */
    bool deadline_wake = error == ESP_OK && timer_only && for_deadline;
    int64_t woke_us = esp_timer_get_time();
    portENTER_CRITICAL(&roundie_power_shared.lock);
    if (deadline_wake) {
        roundie_power_shared.deadline_wakes++;
        roundie_power_shared.deadline_alert_ms = 0;
        roundie_power_shared.last_deadline_wake_us = woke_us;
    }
    roundie_power_shared.wake_causes = causes;
    roundie_power_shared.last_sleep_us = slept_us;
    if (error == ESP_OK) {
        roundie_power_shared.sleeps++;
        roundie_power_shared.slept_total_us += slept_us;
        if (causes == (1U << ESP_SLEEP_WAKEUP_TIMER)) {
            roundie_power_shared.timer_wakes++;
        } else {
            roundie_power_shared.other_wakes++;
        }
        if (roundie_power_shared.last_wake_us > 0) {
            roundie_power_shared.awake_total_us += started_us - roundie_power_shared.last_wake_us;
            roundie_power_shared.awake_gaps++;
        }
        roundie_power_shared.last_wake_us = started_us + slept_us;
    }
    roundie_pm_woke(&roundie_power_shared.pm, causes, user_wake, error != ESP_OK, slept_us, esp_timer_get_time());
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    sleep_result(user_wake, ROUNDIE_POWER_ALLOWED, error);
    slept = true;
    /* Released before the drift measurement, which waits up to about 1 s (F1). */
    roundie_transition_cancel(&transition);
    wake_tasks(false);
    /* After the GUI was released: the sleep clock's drift against the RTC is
     * taken out of the system time and of the relative deadlines. */
    int64_t rtc_after = 0;
    int64_t system_after = 0;
    if (error == ESP_OK && has_reference && reference_edge(board, &rtc_after, &system_after)) {
        int64_t drift = roundie_power_sleep_error_us((rtc_after - rtc_before) * 1000000, system_after - system_before);
        if (drift != 0 && roundie_clock_port_wall_adjust(-drift)) {
            roundie_elf_deadline4_correct(drift);
            portENTER_CRITICAL(&roundie_power_shared.lock);
            roundie_power_shared.clock_correction_ms = (int32_t)(-drift / 1000);
            portEXIT_CRITICAL(&roundie_power_shared.lock);
            ESP_LOGI(TAG, "Sleep clock corrected by %" PRId64 " ms", -drift / 1000);
        }
    }
    ESP_LOGI(TAG, "Light sleep %" PRId64 " ms, wake causes 0x%08" PRIx32 ", result %s",
             slept_us / 1000, causes, esp_err_to_name(error));
}

/* The sleep and restart steps (docs/architecture/target-proposal.md section
 * 4), in dependency order. All run in the worker. */

/* A sleep condition that does not hold refuses at once, except a runtime that
 * the home application keeps busy: it is unloaded first. */
static roundie_step_result_t sleep_app_poll(void *context, uint32_t epoch)
{
    (void)epoch;
    step_refusal = sleep_refusal(context, false);
    if (step_refusal == ROUNDIE_POWER_ALLOWED) {
        return ROUNDIE_STEP_DONE;
    }
    return step_refusal == ROUNDIE_POWER_REFUSED_APP && park_home() ? ROUNDIE_STEP_PENDING : ROUNDIE_STEP_REFUSED;
}

static roundie_step_result_t restart_app_poll(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    if (!runtime_blocks_restart()) {
        return ROUNDIE_STEP_DONE;
    }
    return park_home() ? ROUNDIE_STEP_PENDING : ROUNDIE_STEP_REFUSED;
}

static void app_undo(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    resume_home();
}

static void set_phase(sleep_phase_t phase)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_shared.phase = phase;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    wake_tasks(false);
}

static void gui_request(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    slept = false;
    set_phase(SLEEP_PARK);
}

static roundie_step_result_t gui_poll(void *context, uint32_t epoch)
{
    (void)epoch;
    portENTER_CRITICAL(&roundie_power_shared.lock);
    bool parked = roundie_power_shared.phase == SLEEP_PARKED;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (parked) {
        return ROUNDIE_STEP_DONE;
    }
    /* A condition that appears while the GUI parks refuses at once. */
    step_refusal = sleep_refusal(context, false);
    if (step_refusal != ROUNDIE_POWER_ALLOWED) {
        return ROUNDIE_STEP_REFUSED;
    }
    step_refusal = ROUNDIE_POWER_REFUSED_BUSY; /* if the deadline passes */
    return ROUNDIE_STEP_PENDING;
}

static void gui_undo(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&roundie_power_shared.lock);
    if (!slept) {
        /* One lock: the GUI must not resume with half a result. */
        roundie_power_shared.user_wake = true;
        roundie_power_shared.refusal = step_refusal;
        roundie_power_shared.sleep_error = ESP_ERR_INVALID_STATE;
        roundie_pm_cancel(&roundie_power_shared.pm, step_refusal, now_us);
    }
    roundie_power_shared.phase = SLEEP_RESUMED;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    wake_tasks(false);
}

/* io_worker parks only at a 4 KiB chunk boundary; give up a sleep rather than
 * wait without bound (docs/storage-io.md requirement 3). */
static void io_request(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    io_park_epoch = roundie_io_worker_park_request();
}

static roundie_step_result_t io_poll(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    step_refusal = ROUNDIE_POWER_REFUSED_STORAGE;
    return roundie_io_worker_parked(io_park_epoch) ? ROUNDIE_STEP_DONE : ROUNDIE_STEP_PENDING;
}

static void io_undo(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    roundie_io_worker_resume();
}

#if CONFIG_ROUNDIE_NETWORK
/* A network request never blocks a sleep or restart: the radio stops first. */
static void network_block(uint32_t reason)
{
    roundie_network_block(reason, true);
}

static void sleep_network_request(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    network_block(ROUNDIE_NETWORK_BLOCK_SLEEP);
}

static void restart_network_request(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    network_block(ROUNDIE_NETWORK_BLOCK_RESTART);
}

static roundie_step_result_t network_poll(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    step_refusal = ROUNDIE_POWER_REFUSED_BUSY; /* if the deadline passes */
    return roundie_network_off() ? ROUNDIE_STEP_DONE : ROUNDIE_STEP_PENDING;
}

static void sleep_network_undo(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    roundie_network_block(ROUNDIE_NETWORK_BLOCK_SLEEP, false);
}

static void restart_network_undo(void *context, uint32_t epoch)
{
    (void)context;
    (void)epoch;
    roundie_network_block(ROUNDIE_NETWORK_BLOCK_RESTART, false);
}
#endif

/* Everything once more with the GUI parked, the wake source included. */
static roundie_step_result_t wake_poll(void *context, uint32_t epoch)
{
    (void)epoch;
    step_refusal = sleep_refusal(context, true);
    portENTER_CRITICAL(&roundie_power_shared.lock);
    /* Something must be shown (an alert): sleeping would leave it dark (F2). */
    bool show = roundie_power_shared.screen_request == SCREEN_REQUEST_ON;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (show && step_refusal == ROUNDIE_POWER_ALLOWED) {
        step_refusal = ROUNDIE_POWER_REFUSED_BUSY;
    }
    if (step_refusal == ROUNDIE_POWER_ALLOWED) {
        return ROUNDIE_STEP_DONE;
    }
    return step_refusal == ROUNDIE_POWER_REFUSED_WAKE_SOURCE ? ROUNDIE_STEP_PENDING : ROUNDIE_STEP_REFUSED;
}

static const roundie_step_t sleep_steps[] = {
    {"app", NULL, sleep_app_poll, app_undo, APP_STEP_MS},
    {"gui", gui_request, gui_poll, gui_undo, GUI_STEP_MS},
#if CONFIG_ROUNDIE_NETWORK
    {"network", sleep_network_request, network_poll, sleep_network_undo, NETWORK_STEP_MS},
#endif
    {"io", io_request, io_poll, io_undo, ROUNDIE_IO_PARK_TIMEOUT_US / 1000},
    {"wake", NULL, wake_poll, NULL, WAKE_STEP_MS},
};

/* The restart itself stores settings and parks io_worker (main/restart.c). */
static const roundie_step_t restart_steps[] = {
    {"app", NULL, restart_app_poll, app_undo, APP_STEP_MS},
#if CONFIG_ROUNDIE_NETWORK
    {"network", restart_network_request, network_poll, restart_network_undo, NETWORK_STEP_MS},
#endif
};

/* A sleep that did not get as far as sleeping. */
static void sleep_aborted(int64_t now_us)
{
    roundie_power_refusal_t refusal = step_refusal;
    portENTER_CRITICAL(&roundie_power_shared.lock);
    /* Before the gui step there is nothing to resume; after it, gui_undo did. */
    if (roundie_power_shared.phase == SLEEP_REQUESTED) {
        roundie_power_shared.phase = SLEEP_IDLE;
        roundie_power_shared.refusal = refusal;
        roundie_pm_cancel(&roundie_power_shared.pm, refusal, now_us);
    }
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    char message[40];
    snprintf(message, sizeof(message), "Uśpienie odrzucone: %s", roundie_power_refusal_name(refusal));
    report(message);
    ESP_LOGW(TAG, "%s (step %s%s)", message, transition.reason != NULL ? transition.reason : "cancel",
             transition.timed_out ? ", timeout" : "");
}

/* The command stays set while its transition runs, so no other command or
 * sleep is accepted meanwhile. */
static void command_done(void)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_shared.command = COMMAND_NONE;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
}

/* Only for a RUNNING transition: its end is handled once. */
static void run_transition(roundie_board_t *board, int64_t now_us, uint32_t limit_s)
{
    bool sleeping = transition_command == COMMAND_NONE;
    roundie_transition_state_t state = roundie_transition_run(&transition, now_us);
    if (state == ROUNDIE_TRANSITION_ABORTED) {
        if (sleeping) {
            sleep_aborted(now_us);
        } else {
            command_done();
            report("Zamknij aplikację");
        }
        return;
    }
    if (state != ROUNDIE_TRANSITION_READY) {
        return;
    }
    if (sleeping) {
        light_sleep(board, limit_s); /* undoes the steps after the wake */
        return;
    }
    command_done();
    if (transition_command == COMMAND_STORAGE) {
        enter_storage_mode();
    } else {
        restart(transition_command == COMMAND_SAFE_MODE);
    }
    roundie_transition_cancel(&transition); /* reached only when the restart was refused */
}

static void power_worker_step(int64_t now_us)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_board_t *board = roundie_power_shared.board;
    sleep_phase_t phase = roundie_power_shared.phase;
    uint32_t limit_s = roundie_power_shared.sleep_limit_s;
    command_t command = roundie_power_shared.command;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (board == NULL) {
        /* Safe Mode released the power manager: nothing stays stopped or
         * pending. */
        roundie_transition_cancel(&transition);
        if (command != COMMAND_NONE) {
            command_done();
        }
        if (phase != SLEEP_IDLE) {
            set_phase(SLEEP_IDLE);
        }
        return;
    }
    if (transition.state != ROUNDIE_TRANSITION_RUNNING) {
        /* Every request checks the other is absent, so at most one waits. */
        if (command != COMMAND_NONE) {
            transition_command = command;
            roundie_transition_start(&transition, restart_steps, sizeof(restart_steps) / sizeof(restart_steps[0]),
                                     board, ROUNDIE_TRANSITION_FORCE);
        } else if (phase == SLEEP_REQUESTED) {
            transition_command = COMMAND_NONE;
            roundie_transition_start(&transition, sleep_steps, sizeof(sleep_steps) / sizeof(sleep_steps[0]),
                                     board, ROUNDIE_TRANSITION_ABORT);
        }
    }
    if (transition.state == ROUNDIE_TRANSITION_RUNNING) {
        run_transition(board, now_us, limit_s);
    }
}

bool roundie_power_worker_poll(int64_t now_us)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    sleep_phase_t phase_before = roundie_power_shared.phase;
    screen_request_t request_before = roundie_power_shared.screen_request;
    uint32_t message_before = roundie_power_shared.message_serial;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    power_worker_step(now_us);
    portENTER_CRITICAL(&roundie_power_shared.lock);
    sleep_phase_t phase = roundie_power_shared.phase;
    bool changed = phase != phase_before || roundie_power_shared.screen_request != request_before ||
                   roundie_power_shared.message_serial != message_before;
    bool active = roundie_power_shared.command != COMMAND_NONE || phase == SLEEP_REQUESTED ||
                  transition.state == ROUNDIE_TRANSITION_RUNNING;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (changed) {
        wake_tasks(false);
    }
    return active;
}

#if CONFIG_ROUNDIE_DEV_POWER
static const char *phase_name(sleep_phase_t phase)
{
    switch (phase) {
    case SLEEP_IDLE: return "idle";
    case SLEEP_REQUESTED: return "requested";
    case SLEEP_PARK: return "park";
    case SLEEP_PARKED: return "parked";
    case SLEEP_RESUMED: return "resumed";
    }
    return "unknown";
}

#endif

bool roundie_power_diagnostics_hold(uint32_t *handle, uint32_t kinds, uint32_t seconds)
{
    const int64_t now_us = esp_timer_get_time();
    bool held = false;
    portENTER_CRITICAL(&roundie_power_shared.lock);
    if (*handle != 0) {
        /* An expired handle is already released: STALE is expected then. */
        (void)roundie_power_inhibit_release(&roundie_power_shared.inhibitors, *handle, now_us);
        *handle = 0;
    }
    if (seconds > 0) {
        roundie_power_inhibit_handle_t acquired = 0;
        held = roundie_power_inhibit_acquire(&roundie_power_shared.inhibitors, ROUNDIE_POWER_OWNER_DIAGNOSTICS,
                                             kinds, now_us, (int64_t)seconds * 1000000, &acquired) ==
               ROUNDIE_POWER_INHIBIT_OK;
        if (held) {
            *handle = acquired;
        }
    }
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    wake_tasks(false); /* the GUI applies a display inhibitor's change (E5b.1) */
    return held;
}

void roundie_power_set_gui_wake(void (*wake)(void))
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_shared.gui_wake = wake;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
}

/* After the unlock: the GUI and, when worker is true, this worker see a
 * change now rather than at their next poll (E5b). */
static void wake_tasks(bool worker)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    void (*gui)(void) = roundie_power_shared.gui_wake;
    void (*self)(void) = roundie_power_shared.worker_wake;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (gui != NULL) {
        gui();
    }
    if (worker && self != NULL) {
        self();
    }
}

void roundie_power_set_worker_wake(void (*wake)(void))
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_shared.worker_wake = wake;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
}

bool roundie_power_request_timed_sleep(uint32_t limit_s)
{
    if (limit_s < 1 || limit_s > 3600) {
        return false;
    }
    bool accepted = false;
    portENTER_CRITICAL(&roundie_power_shared.lock);
    if (roundie_power_shared.board != NULL && roundie_power_shared.phase == SLEEP_IDLE &&
        roundie_power_shared.command == COMMAND_NONE && roundie_power_shared.state == ROUNDIE_POWER_SCREEN_OFF &&
        roundie_power_shared.screen_request == SCREEN_REQUEST_NONE &&
        roundie_pm_request_light_sleep(&roundie_power_shared.pm, esp_timer_get_time()) == ROUNDIE_POWER_ALLOWED) {
        roundie_power_shared.phase = SLEEP_REQUESTED;
        roundie_power_shared.sleep_limit_s = limit_s;
        accepted = true;
    }
    void (*wake)(void) = roundie_power_shared.worker_wake;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (accepted && wake != NULL) {
        wake();
    }
    return accepted;
}

uint32_t roundie_power_light_sleeps(void)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    uint32_t sleeps = roundie_power_shared.sleeps;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    return sleeps;
}

int64_t roundie_power_deadline_wake_us(void)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    int64_t woke = roundie_power_shared.last_deadline_wake_us;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    return woke;
}

void roundie_power_deadline_alerted(uint32_t ms)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_shared.deadline_alert_ms = ms;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
}

void roundie_power_sleep_counters(roundie_power_sleep_counters_t *counters)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    counters->sleeps = roundie_power_shared.sleeps;
    counters->slept_us = roundie_power_shared.slept_total_us;
    counters->timer_wakes = roundie_power_shared.timer_wakes;
    counters->other_wakes = roundie_power_shared.other_wakes;
    counters->awake_us = roundie_power_shared.awake_total_us;
    counters->awake_gaps = roundie_power_shared.awake_gaps;
    counters->causes = roundie_power_shared.wake_causes;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
}

void roundie_power_battery_alert(uint8_t alert)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_shared.battery_alert = alert;
    roundie_power_shared.battery_alert_serial++;
    if (alert != 0 && roundie_power_shared.board != NULL) {
        roundie_power_shared.screen_request = SCREEN_REQUEST_ON;
    }
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    wake_tasks(false);
}

void roundie_power_wake_screen(void)
{
    portENTER_CRITICAL(&roundie_power_shared.lock);
    if (roundie_power_shared.board != NULL) {
        roundie_power_shared.screen_request = SCREEN_REQUEST_ON;
    }
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    wake_tasks(false);
}

#if CONFIG_ROUNDIE_DEV_POWER
void roundie_power_command(char *line, bool discard)
{
    char id[9] = "00000000";
    esp_err_t error = ESP_ERR_INVALID_ARG;
    roundie_power_inhibit_handle_t handle = 0;
    size_t length = strlen(line);
    if (length >= 14 && memcmp(line, "!RW1 ", 5) == 0 && line[13] == ' ') {
        bool valid_id = true;
        for (size_t i = 5; i < 13; i++) {
            valid_id = valid_id && ((line[i] >= '0' && line[i] <= '9') ||
                                    (line[i] >= 'a' && line[i] <= 'f'));
        }
        if (valid_id) {
            memcpy(id, line + 5, 8);
        }
        const char *operation = line + 14;
        portENTER_CRITICAL(&roundie_power_shared.lock);
        bool bound = roundie_power_shared.board != NULL;
        bool idle = roundie_power_shared.phase == SLEEP_IDLE;
        portEXIT_CRITICAL(&roundie_power_shared.lock);
        if (!valid_id || discard || length >= 64) {
            error = ESP_ERR_INVALID_ARG;
        } else if (strcmp(operation, "STATUS") == 0) {
            error = ESP_OK;
        } else if (!bound) {
            error = ESP_ERR_INVALID_STATE;
        } else if (strcmp(operation, "SCREEN OFF") == 0 || strcmp(operation, "SCREEN ON") == 0) {
            portENTER_CRITICAL(&roundie_power_shared.lock);
            roundie_power_shared.screen_request = operation[8] == 'F' ? SCREEN_REQUEST_OFF : SCREEN_REQUEST_ON;
            portEXIT_CRITICAL(&roundie_power_shared.lock);
            error = ESP_OK;
        } else if (strcmp(operation, "STORAGE") == 0) {
            /* The same request as the power menu item, so the parking path can be tested. */
            portENTER_CRITICAL(&roundie_power_shared.lock);
            bool accepted = roundie_power_shared.command == COMMAND_NONE && roundie_power_shared.phase == SLEEP_IDLE;
            if (accepted) {
                roundie_power_shared.command = COMMAND_STORAGE;
            }
            portEXIT_CRITICAL(&roundie_power_shared.lock);
            error = accepted ? ESP_OK : ESP_ERR_INVALID_STATE;
        } else if (strncmp(operation, "SLEEP ", 6) == 0) {
            /* Diagnostics always carry a timer so the host gets USB back. */
            char *end = NULL;
            long seconds = strtol(operation + 6, &end, 10);
            if (end == NULL || *end != '\0' || seconds < 1 || seconds > 3600) {
                error = ESP_ERR_INVALID_ARG;
            } else if (!idle) {
                error = ESP_ERR_INVALID_STATE;
            } else {
                portENTER_CRITICAL(&roundie_power_shared.lock);
                bool accepted = roundie_power_shared.phase == SLEEP_IDLE &&
                    roundie_power_shared.command == COMMAND_NONE &&
                    roundie_pm_request_light_sleep(&roundie_power_shared.pm, esp_timer_get_time()) ==
                        ROUNDIE_POWER_ALLOWED;
                if (accepted) {
                    roundie_power_shared.phase = SLEEP_REQUESTED;
                    roundie_power_shared.sleep_limit_s = (uint32_t)seconds;
                }
                portEXIT_CRITICAL(&roundie_power_shared.lock);
                error = accepted ? ESP_OK : ESP_ERR_INVALID_STATE;
            }
        } else if (strcmp(operation, "DEEPSLEEP") == 0) {
            /* M8-B: deep sleep is modelled but not validated on the 1.85B
             * (no confirmed autonomous wake and USB recovery): the request
             * is recorded and refused, never executed. */
            portENTER_CRITICAL(&roundie_power_shared.lock);
            int64_t now_us = esp_timer_get_time();
            bool modelled = roundie_power_shared.phase == SLEEP_IDLE &&
                roundie_pm_request_deep_sleep(&roundie_power_shared.pm, now_us) == ROUNDIE_POWER_ALLOWED;
            if (modelled) {
                roundie_pm_cancel(&roundie_power_shared.pm, ROUNDIE_POWER_REFUSED_UNSUPPORTED, now_us);
            }
            portEXIT_CRITICAL(&roundie_power_shared.lock);
            error = modelled ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_INVALID_STATE;
        } else if (strncmp(operation, "INHIBIT ", 8) == 0) {
            /* INHIBIT <kinds 1..7> <seconds 1..600>: a diagnostics-owned
             * inhibitor, for tests of admission, release and expiry. */
            char *end = NULL;
            long kinds = strtol(operation + 8, &end, 10);
            long seconds = 0;
            if (end != NULL && *end == ' ') {
                seconds = strtol(end + 1, &end, 10);
            }
            if (end == NULL || *end != '\0' || kinds < 1 || kinds > (long)ROUNDIE_POWER_INHIBIT_KINDS ||
                seconds < 1 || seconds > 600) {
                error = ESP_ERR_INVALID_ARG;
            } else {
                portENTER_CRITICAL(&roundie_power_shared.lock);
                roundie_power_inhibit_result_t result = roundie_power_inhibit_acquire(
                    &roundie_power_shared.inhibitors, ROUNDIE_POWER_OWNER_DIAGNOSTICS, (uint32_t)kinds,
                    esp_timer_get_time(), (int64_t)seconds * 1000000, &handle);
                portEXIT_CRITICAL(&roundie_power_shared.lock);
                error = result == ROUNDIE_POWER_INHIBIT_OK ? ESP_OK : ESP_ERR_NO_MEM;
            }
        } else if (strncmp(operation, "RELEASE ", 8) == 0) {
            char *end = NULL;
            unsigned long value = strtoul(operation + 8, &end, 16);
            if (end == NULL || *end != '\0' || value == 0UL || value > UINT32_MAX) {
                error = ESP_ERR_INVALID_ARG;
            } else {
                portENTER_CRITICAL(&roundie_power_shared.lock);
                roundie_power_inhibit_result_t result = roundie_power_inhibit_release(
                    &roundie_power_shared.inhibitors, (roundie_power_inhibit_handle_t)value, esp_timer_get_time());
                portEXIT_CRITICAL(&roundie_power_shared.lock);
                handle = (roundie_power_inhibit_handle_t)value;
                error = result == ROUNDIE_POWER_INHIBIT_OK ? ESP_OK : ESP_ERR_INVALID_STATE;
            }
        } else {
            error = ESP_ERR_INVALID_ARG;
        }
    }
    /* Admission as a sleep request would see it now (wake source excluded). */
    roundie_power_refusal_t admission = ROUNDIE_POWER_REFUSED_NOT_STABLE;
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_board_t *board = roundie_power_shared.board;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    if (board != NULL) {
        admission = sleep_refusal(board, false);
    }
#if CONFIG_ROUNDIE_APP_RUNTIME
    roundie_elf_guard_status_t guard;
    roundie_elf_guard_status(&guard);
#else
    roundie_elf_guard_status_t guard = {0};
#endif
    int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&roundie_power_shared.lock);
    roundie_power_state_t state = roundie_power_shared.state;
    sleep_phase_t phase = roundie_power_shared.phase;
    roundie_power_refusal_t refusal = roundie_power_shared.refusal;
    esp_err_t sleep_error = roundie_power_shared.sleep_error;
    uint32_t sleeps = roundie_power_shared.sleeps;
    uint32_t screen_offs = roundie_power_shared.screen_offs;
    uint32_t wake_causes = roundie_power_shared.wake_causes;
    int64_t last_sleep_us = roundie_power_shared.last_sleep_us;
    bool bound = roundie_power_shared.board != NULL;
    unsigned brightness = roundie_power_shared.brightness;
    roundie_pm_t pm = roundie_power_shared.pm;
    uint32_t deadline_wakes = roundie_power_shared.deadline_wakes;
    uint32_t deadline_alert_ms = roundie_power_shared.deadline_alert_ms;
    int32_t clock_correction_ms = roundie_power_shared.clock_correction_ms;
    uint32_t owners = 0;
    uint32_t held = roundie_power_inhibit_held(&roundie_power_shared.inhibitors, &owners);
    uint32_t kinds = roundie_power_inhibit_active(&roundie_power_shared.inhibitors);
    uint32_t stale = roundie_power_shared.inhibitors.stale_releases;
    uint32_t expired = roundie_power_shared.inhibitors.expired;
    uint32_t full = roundie_power_shared.inhibitors.full;
    portEXIT_CRITICAL(&roundie_power_shared.lock);
    static const char *const guard_names[] = {"pending", "armed", "failed"};
    char response[1280];
    int length_out = snprintf(response, sizeof(response),
        "\n!RW1 %s %d {\"bound\":%u,\"state\":\"%s\",\"phase\":\"%s\",\"refusal\":\"%s\","
        "\"sleep_error\":%d,\"sleeps\":%" PRIu32 ",\"last_sleep_ms\":%" PRId64 ",\"wake_causes\":%" PRIu32 ","
        "\"screen_offs\":%" PRIu32 ",\"timeout_s\":%d,\"safety_s\":%d,"
        "\"pm\":\"%s\",\"pm_from\":\"%s\",\"pm_age_ms\":%" PRId64 ",\"transitions\":%" PRIu32 ","
        "\"rejected\":%" PRIu32 ",\"attempts\":%" PRIu32 ",\"refused\":%" PRIu32 ",\"last_refusal\":\"%s\","
        "\"admission\":\"%s\",\"light_sleeps\":%" PRIu32 ",\"user_wakes\":%" PRIu32 ",\"timer_wakes\":%" PRIu32 ","
        "\"deadline_wakes\":%" PRIu32 ",\"deadline_alert_ms\":%" PRIu32 ",\"clock_correction_ms\":%" PRId32 ",\"sleep_errors\":%" PRIu32 ",\"t_active_ms\":%" PRId64 ",\"t_screen_off_ms\":%" PRId64 ","
        "\"t_light_sleep_ms\":%" PRId64 ",\"t_pending_ms\":%" PRId64 ",\"t_resuming_ms\":%" PRId64 ","
        "\"suspend_ms\":%" PRId64 ",\"suspend_max_ms\":%" PRId64 ",\"resume_ms\":%" PRId64 ",\"resume_max_ms\":%" PRId64 ","
        "\"inhibitors\":%" PRIu32 ",\"inhibit_kinds\":%" PRIu32 ",\"inhibit_owners\":%" PRIu32 ","
        "\"inhibit_stale\":%" PRIu32 ",\"inhibit_expired\":%" PRIu32 ",\"inhibit_full\":%" PRIu32 ","
        "\"handle\":\"%08" PRIx32 "\",\"guard\":\"%s\",\"guard_pending\":%u,\"guard_checks\":%" PRIu32 ","
        "\"guard_failures\":%" PRIu32 ",\"guard_lost\":%" PRIu32 ",\"brightness\":%u}\n",
        id, (int)error, bound, roundie_power_state_name(state), phase_name(phase),
        roundie_power_refusal_name(refusal), (int)sleep_error, sleeps, last_sleep_us / 1000,
        wake_causes, screen_offs, CONFIG_ROUNDIE_POWER_SCREEN_TIMEOUT_SECONDS,
        CONFIG_ROUNDIE_POWER_SLEEP_SAFETY_SECONDS,
        roundie_pm_state_name(pm.state), roundie_pm_state_name(pm.last_from),
        (now_us - pm.last_transition_us) / 1000, pm.transitions, pm.rejected, pm.attempts, pm.refused,
        roundie_power_refusal_name(pm.last_refusal), roundie_power_refusal_name(admission), pm.light_sleeps,
        pm.user_wakes, pm.timer_wakes, deadline_wakes, deadline_alert_ms, clock_correction_ms, pm.sleep_errors,
        roundie_pm_time_in(&pm, ROUNDIE_PM_ACTIVE, now_us) / 1000,
        roundie_pm_time_in(&pm, ROUNDIE_PM_SCREEN_OFF, now_us) / 1000,
        roundie_pm_time_in(&pm, ROUNDIE_PM_LIGHT_SLEEP, now_us) / 1000,
        roundie_pm_time_in(&pm, ROUNDIE_PM_LIGHT_SLEEP_PENDING, now_us) / 1000,
        roundie_pm_time_in(&pm, ROUNDIE_PM_RESUMING, now_us) / 1000,
        pm.last_suspend_us / 1000, pm.max_suspend_us / 1000, pm.last_resume_us / 1000, pm.max_resume_us / 1000,
        held, kinds, owners, stale, expired, full, handle,
        guard_names[guard.state <= ROUNDIE_ELF_GUARD_FAILED ? guard.state : 0], guard.recheck_pending,
        guard.checks, guard.failures, guard.lost, brightness);
    if (length_out > 0 && (size_t)length_out < sizeof(response)) {
        usb_serial_jtag_write_bytes(response, (size_t)length_out, pdMS_TO_TICKS(100));
    }
    wake_tasks(true); /* a request is acted on at the worker's next pass */
}
#endif
#endif
