#include <inttypes.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_vfs_eventfd.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lvgl.h"
#include "roundie_board.h"
#include "time_protocol.h"
#include "clock_diagnostic.h"
#include "roundie_wall_clock.h"
#include "display_scale.h"
#include "storage_diagnostics.h"
#include "ota_diagnostics.h"
#include "recovery_diagnostics.h"
#include "app_runtime.h"
#include "roundie_elf.h"
#include "roundie_trace.h"
#include "roundie_elf_power.h"
#include "roundie_elf_motion.h"
#include "roundie_elf_input.h"
#include "roundie_elf_ui.h"
#include "roundie_elf_draw.h"
#include "roundie_elf_random.h"
#include "roundie_elf_deadline.h"
#include "roundie_clock_port.h"
#include "roundie_packages.h"
#include "roundie_motion_sampler.h"
#include "watchdog_gap.h"
#include "input_latency.h"
#include "roundie_elf_audio.h"
#include "roundie_platform.h"
#include "rep/rep4_motion.h"
#include "rep/rep4_power.h"
#include "elf_diagnostics.h"
#include "package_diagnostics.h"
#include "face_diagnostics.h"
#include "roundie_watchface.h"
#include "gui_diagnostics.h"
#include "stall_probe.h"
#include "heap_audit.h"
#include "roundie_launcher.h"
#include "roundie_app_ui.h"
#include "power_manager.h"
#include "setting_persist.h"
#include "restart.h"
#include "gauge_diagnostics.h"
#include "gauge_learning_service.h"
#include "roundie_storage_mode.h"
#include "roundie_elf_crash.h"
#include "storage_mode_screen.h"
#include "update_screen.h"
#if CONFIG_ROUNDIE_NETWORK
#include "network_console.h"
#include "roundie_network.h"
#endif
#include "storage_import.h"
#include "io_worker.h"
#include "roundie_storage_io.h"
#include "audio_diagnostics.h"
#include "roundie_audio.h"
#include "local_time.h"
#if CONFIG_ROUNDIE_DEV_TIME_SYNC || CONFIG_ROUNDIE_RECOVERY_USB
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif

_Static_assert(sizeof(time_t) == 8, "RTC requires ESP-IDF 64-bit time_t");

#define DISPLAY_WIDTH ROUNDIE_BOARD_DISPLAY_WIDTH
#define DISPLAY_HEIGHT ROUNDIE_BOARD_DISPLAY_HEIGHT
#define DISPLAY_STRIP_LINES ROUNDIE_BOARD_DISPLAY_STRIP_LINES
/* The UI canvas is part of the application contract. A larger panel shows it
 * upscaled (display_scale.h, docs/display-rendering.md); a panel of the same
 * size keeps the direct path. */
#define CANVAS_WIDTH ROUNDIE_UI_WIDTH
#define CANVAS_HEIGHT ROUNDIE_UI_HEIGHT
#define DISPLAY_SCALED (DISPLAY_WIDTH != CANVAS_WIDTH || DISPLAY_HEIGHT != CANVAS_HEIGHT)
_Static_assert(DISPLAY_WIDTH >= CANVAS_WIDTH && DISPLAY_HEIGHT >= CANVAS_HEIGHT,
               "the board's panel must not be smaller than the UI canvas");
#if DISPLAY_SCALED
_Static_assert(ROUNDIE_BOARD_DISPLAY_ALIGN == 1 || ROUNDIE_BOARD_DISPLAY_ALIGN == 2,
               "the scaler aligns panel windows to 1 or 2 pixels");
_Static_assert(DISPLAY_WIDTH % ROUNDIE_BOARD_DISPLAY_ALIGN == 0 &&
               DISPLAY_HEIGHT % ROUNDIE_BOARD_DISPLAY_ALIGN == 0,
               "the panel edges must be aligned");
#else
_Static_assert(ROUNDIE_BOARD_DISPLAY_ALIGN == 1, "the direct path sends LVGL areas unrounded");
#endif
_Static_assert((ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_ROUND_DISPLAY) != 0,
               "the launcher and round UI need a round panel");
/* E5b/E5b.1: the GUI sleeps until a wake (a touch interrupt or BOOT edge, an
 * application UI command, transition or injected value, a launcher status
 * change, an offered face, a power change) or its next deadline: the next
 * LVGL timer and the earliest deadline of the power policy, the face, quick
 * settings, the self-test and the visible sensor labels (gui_next_deadline).
 * LVGL reads touch (LV_DEF_REFR_PERIOD) only while a touch is in progress.
 * GUI_POLL_MS remains the period of what has no wake: the storage screen, and
 * touch and BOOT on a board without their interrupts. */
#define GUI_POLL_MS 33U
/* A longer wait leaves the task watchdog (a waiting task cannot hang). */
#define GUI_WATCHDOG_WAIT_MS 2000U
/* A binary semaphore, not the GUI task's notification: that one is the LCD
 * transfer completion (flush_done), which a wake must not satisfy. */
static SemaphoreHandle_t gui_wake_semaphore;

/* Any task (not an ISR), no lock held. */
static void gui_wake(void)
{
    SemaphoreHandle_t semaphore = gui_wake_semaphore;
    if (semaphore != NULL) {
        (void)xSemaphoreGive(semaphore);
    }
}

#if CONFIG_ROUNDIE_APP_RUNTIME
/* Interrupt context, nothing else recorded: the launcher's frame copy
 * completion. Returns whether a task was woken (the caller yields). */
static bool gui_wake_isr(void)
{
    SemaphoreHandle_t semaphore = gui_wake_semaphore;
    BaseType_t woken = pdFALSE;
    if (semaphore != NULL) {
        (void)xSemaphoreGiveFromISR(semaphore, &woken);
    }
    return woken == pdTRUE;
}
#endif

#if CONFIG_ROUNDIE_APP_RUNTIME
/* ABI 4 time and deadline services (section 12.11). The table is kept
 * across a software restart; the timer wakes the GUI task, which fires. */
static RTC_NOINIT_ATTR roundie_deadline_table_t deadline_table;
static esp_timer_handle_t deadline_timer;

static void deadline_due(void *context)
{
    (void)context;
    gui_wake();
}

static void deadline_schedule(int64_t delay_us)
{
    if (deadline_timer == NULL) {
        return;
    }
    (void)esp_timer_stop(deadline_timer); /* not running is not an error here */
    if (delay_us >= 0) {
        esp_err_t error = esp_timer_start_once(deadline_timer, (uint64_t)delay_us + 1000U);
        if (error != ESP_OK) {
            ESP_LOGE("deadline", "timer: %s", esp_err_to_name(error));
        }
    }
}

static bool deadline_wall(uint32_t *days, uint32_t *ms_of_day, int64_t *utc_seconds)
{
    roundie_elf_clock_t clock;
    if (!roundie_local_time_sample(&clock, utc_seconds)) {
        return false;
    }
    *days = clock.days;
    *ms_of_day = clock.ms_of_day;
    return true;
}

/* The system's alert: the tone preempts an application's audio stream. */
static void deadline_alert(void)
{
#if CONFIG_ROUNDIE_POWER
    roundie_power_wake_screen();
    /* E4b gate: the notification within 500 ms of the wake made for it. */
    int64_t woke = roundie_power_deadline_wake_us();
    int64_t since = esp_timer_get_time() - woke;
    if (woke != 0 && since < 10000000) {
        ESP_LOGI("deadline", "notification %" PRId64 " ms after the wake", since / 1000);
        roundie_power_deadline_alerted((uint32_t)(since / 1000) + 1U);
    }
#endif
    /* The full system cap, 3 s: at 40 % (codec volume 20) a 1 s tone went
     * unheard; measured by the microphone it was 15 dB below this. */
    esp_err_t error = roundie_audio_play_alarm(880, 3000, 100);
    if (error != ESP_OK) {
        ESP_LOGW("deadline", "tone: %s", esp_err_to_name(error));
    }
}

/* The wall-clock alarms in NVS. system_worker writes them: a flash write
 * must not run in the GUI task or in an application callback. */
static void system_worker_wake(void);

static bool deadline_write(void)
{
    static roundie_deadline_store_t store;
    static roundie_deadline_store_t stored;
    roundie_elf_deadline4_export(&store);
    nvs_handle_t handle;
    esp_err_t error = nvs_open("deadline", NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        size_t size = sizeof(stored);
        /* Unchanged: no write. Nothing stored and nothing to store: none. */
        esp_err_t read = nvs_get_blob(handle, "alarms", &stored, &size);
        bool same = read == ESP_OK && size == sizeof(stored) && memcmp(&stored, &store, sizeof(store)) == 0;
        if (!same && !(read == ESP_ERR_NVS_NOT_FOUND && store.count == 0)) {
            error = nvs_set_blob(handle, "alarms", &store, sizeof(store));
            if (error == ESP_OK) {
                error = nvs_commit(handle);
            }
        }
        nvs_close(handle);
    }
    if (error != ESP_OK) {
        ESP_LOGE("deadline", "alarms not stored: %s", esp_err_to_name(error));
    }
    return error == ESP_OK;
}

static roundie_setting_t deadline_setting = {.write = deadline_write};

static void deadline_changed(void)
{
    roundie_setting_changed(&deadline_setting);
    system_worker_wake();
}

static void deadline_load(void)
{
    static roundie_deadline_store_t store;
    size_t size = sizeof(store);
    nvs_handle_t handle;
    if (nvs_open("deadline", NVS_READONLY, &handle) != ESP_OK) {
        return; /* nothing stored yet */
    }
    esp_err_t error = nvs_get_blob(handle, "alarms", &store, &size);
    nvs_close(handle);
    if (error == ESP_OK && (size != sizeof(store) || !roundie_elf_deadline4_import(&store))) {
        ESP_LOGE("deadline", "stored alarms ignored: unknown version or damaged");
    } else if (error == ESP_OK) {
        ESP_LOGI("deadline", "stored alarms loaded: %" PRIu32, store.count);
    }
}

static void deadline_start(void)
{
    const esp_timer_create_args_t timer = {.callback = deadline_due, .name = "deadline"};
    esp_err_t error = esp_timer_create(&timer, &deadline_timer);
    if (error != ESP_OK) {
        ESP_LOGE("deadline", "timer: %s", esp_err_to_name(error));
    }
    static const roundie_elf_deadline_port_t port = {roundie_clock_port_retention_timer_us, deadline_schedule,
                                                     deadline_wall, deadline_alert, deadline_changed};
    roundie_elf_deadline4_configure(&port, &deadline_table);
    deadline_load();
}
#endif

#if CONFIG_ROUNDIE_APP_RUNTIME
/* The user's microphone switch (section 7.1), kept in NVS across restarts.
 * system_worker writes it: the GUI task must not wait for flash. */
static atomic_bool microphone_on = true;
static bool microphone_write(void);
static roundie_setting_t microphone_setting = {.write = microphone_write};

static void microphone_wake(void)
{
    gui_wake(); /* the recording indicator follows the capture path */
}

static bool microphone_switch(bool toggle)
{
    bool allowed = atomic_load(&microphone_on);
    if (toggle) {
        allowed = !allowed;
        atomic_store(&microphone_on, allowed);
        roundie_elf_audio_in4_set_allowed(allowed);
        roundie_setting_changed(&microphone_setting);
        system_worker_wake();
    }
    return allowed;
}

static bool microphone_write(void)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open("audio", NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_u8(handle, "mic", atomic_load(&microphone_on) ? 1 : 0);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (error != ESP_OK) {
        ESP_LOGE("microphone", "switch not stored: %s", esp_err_to_name(error));
    }
    return error == ESP_OK;
}

/* A change that could not be stored is shown, not only logged: after a restart
 * the old value would return. */
#if CONFIG_ROUNDIE_NETWORK
static roundie_setting_t network_setting = {.write = roundie_network_store_switch};
#endif

static bool settings_persist(int64_t now_us)
{
    roundie_setting_result_t alarms = roundie_setting_persist(&deadline_setting, now_us);
    roundie_setting_result_t microphone = roundie_setting_persist(&microphone_setting, now_us);
    roundie_setting_result_t network = ROUNDIE_SETTING_STORED;
#if CONFIG_ROUNDIE_NETWORK
    network = roundie_setting_persist(&network_setting, now_us);
#endif
    bool stored = alarms == ROUNDIE_SETTING_STORED && microphone == ROUNDIE_SETTING_STORED &&
                  network == ROUNDIE_SETTING_STORED;
#if CONFIG_ROUNDIE_POWER
    /* Before a restart every change still missing is shown again. */
    if (alarms == ROUNDIE_SETTING_FAILED || microphone == ROUNDIE_SETTING_FAILED ||
        network == ROUNDIE_SETTING_FAILED ||
        (!stored && now_us == INT64_MAX)) {
        roundie_power_battery_alert(ROUNDIE_POWER_ALERT_SETTING_NOT_SAVED);
    }
#endif
    return stored;
}

static bool settings_flush(void)
{
    bool stored = settings_persist(INT64_MAX);
    if (roundie_watchface_save_pending()) {
#if CONFIG_ROUNDIE_POWER
        roundie_power_battery_alert(ROUNDIE_POWER_ALERT_SETTING_NOT_SAVED);
#endif
        stored = false;
    }
    return stored;
}

/* At boot, before any application or diagnostic can record. */
static void microphone_load(void)
{
    nvs_handle_t handle;
    uint8_t stored = 1;
    if (nvs_open("audio", NVS_READONLY, &handle) == ESP_OK) {
        esp_err_t error = nvs_get_u8(handle, "mic", &stored);
        if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE("microphone", "switch unreadable (%s): off", esp_err_to_name(error));
            stored = 0; /* unknown consent is not consent */
        }
        nvs_close(handle);
    }
    atomic_store(&microphone_on, stored != 0);
    roundie_audio_capture_set_hook(microphone_wake);
    roundie_audio_capture_set_allowed(stored != 0);
}
#endif

#if CONFIG_ROUNDIE_NETWORK && CONFIG_ROUNDIE_APP_RUNTIME
/* The user's Wi-Fi switch in quick settings; system_worker stores it. */
static bool network_switch(bool toggle)
{
    bool enabled = roundie_network_enabled();
    if (toggle) {
        enabled = !enabled;
        roundie_network_set_enabled(enabled);
        roundie_setting_changed(&network_setting);
        system_worker_wake();
    }
    return enabled;
}
#endif

/* Interrupt context: the board's touch and BOOT interrupts (E5b.1). */
static void gui_wake_from_isr(void)
{
    roundie_input_latency_isr();
    SemaphoreHandle_t semaphore = gui_wake_semaphore;
    BaseType_t woken = pdFALSE;
    if (semaphore != NULL) {
        (void)xSemaphoreGiveFromISR(semaphore, &woken);
    }
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

/* E5b.1: the executor waits here for the GUI to complete a UI transition
 * (roundie_ui_set_transition_wait). Its own semaphore: neither the GUI wake
 * nor a task notification, which belong to other waits. */
static SemaphoreHandle_t transition_semaphore;

static void transition_block(uint32_t timeout_ms)
{
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (ticks == 0) {
        ticks = 1;
    }
    (void)xSemaphoreTake(transition_semaphore, ticks);
}

static void transition_done(void)
{
    (void)xSemaphoreGive(transition_semaphore);
}

/* LCD transfer errors, published by the GUI for the system worker's health
 * log (E5b.1: the GUI no longer wakes for it). */
static _Atomic unsigned gui_lcd_errors;
#define GUI_PRIORITY 3

static const char *TAG = "roundie";

typedef struct {
    roundie_board_t *board;
    lv_display_t *display;
    lv_obj_t *touch_label;
    lv_obj_t *brightness_label;
    lv_obj_t *i2c_label;
    lv_obj_t *rtc_label;
    lv_obj_t *battery_label;
    lv_obj_t *battery_detail_label;
    lv_obj_t *ota_label;
    TaskHandle_t gui_task;
    bool transfer_pending;
    bool display_fault;
    unsigned transfer_errors;
    unsigned completed_transfers;
    int64_t transfer_started_us;
    portMUX_TYPE dma_lock;
    int64_t dma_done_us;
    uint32_t dma_completions;
    roundie_gui_work_t work;
    int64_t render_started_us;
    int64_t refresh_started_us;
    uint64_t iteration_id;
    uint64_t transfer_iteration_id;
    uint64_t transfer_id;
    bool was_pressed;
    uint16_t last_x;
    uint16_t last_y;
    bool touch_error_logged;
    int64_t touch_retry_after_us;
    uint8_t brightness_percent;
    bool touch_available;
#if DISPLAY_SCALED
    /* GUI task only. */
    roundie_scale_carry_t carry;
    uint16_t *scale_output[2]; /* panel chunks; chunk n uses scale_output[n % 2] */
    uint16_t *scale_carry_pixels;
    uint32_t collected_completions;
    uint64_t collected_busy_us;
    /* Under dma_lock: written by the GUI task before a draw, read by the ISR. */
    int64_t chunk_submitted_us[2];
    /* Under dma_lock: written by the ISR. */
    uint64_t dma_busy_us;
    uint32_t dma_busy_max_us;
#endif
} gui_state_t;

typedef struct {
    portMUX_TYPE lock;
    roundie_board_t *board;
    roundie_rtc_sample_t rtc;
    roundie_battery_sample_t battery;
    bool board_ready;
} sensor_state_t;

static sensor_state_t sensors = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
};

/* Wall time is valid only after a trusted sync (roundie_wall_clock.h,
 * docs/rtc-time-sync.md). */
#define BOARD_HAS_RTC ((ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_RTC) != 0)

/* ABI 4 power service (docs/device-services.md section 12.10): the board's
 * battery senses and readings in board-neutral terms. */
static uint32_t power4_features(void)
{
    const uint32_t senses = ROUNDIE_BOARD_BATTERY_SENSES;
    uint32_t features = REP_POWER_F_BATTERY;
    if ((senses & ROUNDIE_BOARD_BATTERY_PERCENT) != 0) {
        features |= REP_POWER_F_PERCENT;
    }
    if ((senses & ROUNDIE_BOARD_BATTERY_VOLTAGE) != 0) {
        features |= REP_POWER_F_VOLTAGE;
    }
    if ((senses & ROUNDIE_BOARD_BATTERY_CURRENT) != 0) {
        features |= REP_POWER_F_CURRENT;
    }
    if ((senses & ROUNDIE_BOARD_BATTERY_TEMPERATURE) != 0) {
        features |= REP_POWER_F_TEMPERATURE;
    }
    if ((senses & ROUNDIE_BOARD_BATTERY_EXTERNAL_POWER) != 0) {
        features |= REP_POWER_F_SOURCE;
    }
    if ((senses & ROUNDIE_BOARD_BATTERY_CHARGE_DONE) != 0) {
        features |= REP_POWER_F_FULL;
    }
#if CONFIG_ROUNDIE_POWER
    /* Leases act through the power manager's GUI half (power_gui.c). */
    features |= REP_POWER_F_LEASE_KEEP_SCREEN_ON | REP_POWER_F_LEASE_BRIGHTNESS;
#endif
    return features;
}

/* ABI 4 motion service (section 12.9): the sampler runs the IMU only while
 * an application's subscription asks for it, and waits without a timeout
 * otherwise (no wake-up, sensor disabled). */
static TaskHandle_t motion_task;

/* E5b.1: after a failed read, start or stop the sampler waits before the
 * next attempt, doubling from ROUNDIE_MOTION_RETRY_MIN_MS to _MAX_MS. On an
 * address NACK the IDF 6.1 I2C master busy-waits until the bus is idle, up to
 * the transfer timeout (esp_driver_i2c/i2c_master.c, s_i2c_send_commands), and
 * this task runs at priority 4 on the executor's core: retried at the sample
 * period it could starve the executor (docs/performance-tracing.md). The
 * decisions are host-tested (roundie_motion_sampler.h, E5b.2). */
static void motion_demand_changed(void)
{
    if (motion_task != NULL) {
        xTaskNotifyGive(motion_task);
    }
}

static void motion_sampler(void *argument)
{
    roundie_board_t *board = argument;
    roundie_motion_sampler_t sampler;
    roundie_motion_sampler_init(&sampler);
    /* Power-down until a subscription asks: done here, not at board start,
     * because the chip needs 15 ms after its reset and runs its accelerometer
     * once first (components/roundie_board/qmi8658.h). */
    esp_err_t idle = roundie_board_motion_stop(board);
    if (idle != ESP_OK) {
        ESP_LOGW(TAG, "Motion power-down: %s", esp_err_to_name(idle));
    }
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        uint32_t period_us = 0;
        uint32_t sensors = roundie_elf_motion4_demand(&period_us);
        if (roundie_motion_sampler_differs(&sampler, sensors, period_us)) {
            esp_err_t error = ESP_OK;
            if (sensors == 0) {
                error = roundie_board_motion_stop(board);
            } else {
                error = roundie_board_motion_start(board, (sensors & REP_MOTION_SENSOR_GYRO) != 0, period_us);
            }
            if (error != ESP_OK && sampler.retry_ms == 0) {
                /* A retried start or stop is logged once. */
                ESP_LOGE(TAG, "Motion %s: %s", sensors == 0 ? "stop" : "start", esp_err_to_name(error));
            }
            uint32_t wait_ms = roundie_motion_sampler_applied(&sampler, sensors, period_us, error == ESP_OK);
            wake = xTaskGetTickCount();
            if (wait_ms > 0) {
                /* A demand change (its notification) ends the wait early. */
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
                continue;
            }
        }
        if (!sampler.running) {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        roundie_motion_reading_t reading;
        ROUNDIE_TRACE_BEGIN(ROUNDIE_TRACE_MOTION_READ);
        esp_err_t error = roundie_board_motion_read(board, &reading);
        ROUNDIE_TRACE_END(ROUNDIE_TRACE_MOTION_READ);
        roundie_motion_read_t result = ROUNDIE_MOTION_READ_OK;
        if (error == ESP_ERR_INVALID_STATE) {
            result = ROUNDIE_MOTION_READ_NOT_RUNNING;
        } else if (error != ESP_OK) {
            result = ROUNDIE_MOTION_READ_FAILED;
        }
        if (error == ESP_OK) {
            roundie_elf_motion_sample_t sample = {
                .accel_valid = reading.accel_valid,
                .gyro_valid = reading.gyro_valid,
                .sampled_us = roundie_time_us(),
            };
            memcpy(sample.accel_mg, reading.accel_mg, sizeof(sample.accel_mg));
            memcpy(sample.gyro_ddps, reading.gyro_ddps, sizeof(sample.gyro_ddps));
            roundie_elf_motion4_update(&sample);
        } else if (!sampler.read_failed || result == ROUNDIE_MOTION_READ_NOT_RUNNING) {
            /* Logged once per run: a sample is simply missed, or the sensor
             * the driver stopped is started again. */
            ESP_LOGW(TAG, "Motion read: %s%s", esp_err_to_name(error),
                     result == ROUNDIE_MOTION_READ_NOT_RUNNING ? " (sensor stopped, restarting)" : "");
        }
        uint32_t wait_ms = roundie_motion_sampler_read_done(&sampler, result);
        if (wait_ms > 0) {
            /* A demand change (its notification) ends the wait early. */
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
            wake = xTaskGetTickCount();
            continue;
        }
        TickType_t ticks = pdMS_TO_TICKS(sampler.run_period_us / 1000U);
        if (ticks == 0) {
            ticks = 1;
        }
        TickType_t elapsed = xTaskGetTickCount() - wake;
        if (elapsed >= ticks) {
            /* Behind schedule (a slow read): restart the period instead of
             * reading back to back to catch up. */
            wake = xTaskGetTickCount();
            continue;
        }
        wake += ticks;
        /* A demand change (its notification: the instance stopped or was
         * suspended, EABI-F D1) ends the wait early, so the sensor stops now
         * rather than after the period. The period restarts from the
         * notification. */
        if (ulTaskNotifyTake(pdTRUE, ticks - elapsed) > 0) {
            wake = xTaskGetTickCount();
        }
    }
}

static void motion4_start(roundie_board_t *board)
{
    roundie_motion_limits_t limits;
    if ((ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_MOTION) == 0 || !roundie_board_motion_limits(board, &limits)) {
        return;
    }
    /* On the executor's core: woken from the other core, the executor ran
     * 3.4 ms (mean) after the post; from this core 0.15 ms (1.85B,
     * docs/device-services.md section 12.9; the cause is a separate,
     * open audit). The stack used 1328 bytes with a log call. */
    if (xTaskCreatePinnedToCore(motion_sampler, "motion", 2560, board, 4, &motion_task, ROUNDIE_ELF_EXECUTOR_CORE) !=
        pdPASS) {
        ESP_LOGE(TAG, "Motion sampler creation failed; the motion service stays absent");
        return;
    }
    const roundie_elf_motion_config_t config = {
        .sensors = REP_MOTION_SENSOR_ACCEL | (limits.gyro ? REP_MOTION_SENSOR_GYRO : 0U),
        .period_min_us = limits.period_min_us,
        .period_max_us = limits.period_max_us,
        .accel_range_mg = limits.accel_range_mg,
        .gyro_range_dps = limits.gyro_range_dps,
        .demand_changed = motion_demand_changed,
    };
    roundie_elf_motion4_configure(&config);
}

static void power4_publish(const roundie_battery_sample_t *battery)
{
    roundie_elf_power_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.answered = battery->state == ROUNDIE_SENSOR_VALID || battery->state == ROUNDIE_SENSOR_UNCALIBRATED ||
        battery->state == ROUNDIE_SENSOR_BATTERY_ABSENT;
    sample.present = battery->battery_present;
    sample.percent_valid = battery->soc_valid;
    sample.estimated = battery->state != ROUNDIE_SENSOR_VALID;
    sample.voltage_valid = battery->voltage_valid;
    sample.current_valid = battery->current_valid;
    sample.temperature_valid = battery->temperature_valid;
    sample.charging = battery->charging;
    sample.external_power_valid = battery->external_power_valid;
    sample.external_power = battery->external_power;
    sample.charge_done_valid = battery->charge_done_valid;
    sample.charge_done = battery->charge_done;
    sample.percent = battery->soc_percent;
    sample.voltage_mv = battery->voltage_mv;
    sample.current_ma = battery->current_ma;
    sample.temperature_deci_c = (int16_t)battery->temperature_deci_c;
    sample.sampled_us = battery->observed_us;
    roundie_elf_power4_update(&sample);
}

static const char *sensor_state_name(roundie_sensor_state_t state)
{
    switch (state) {
    case ROUNDIE_SENSOR_VALID: return "valid";
    case ROUNDIE_SENSOR_NOT_FOUND: return "not found";
    case ROUNDIE_SENSOR_COMM_ERROR: return "I2C error";
    case ROUNDIE_SENSOR_INVALID: return "invalid data";
    case ROUNDIE_SENSOR_UNAVAILABLE: return "unavailable";
    case ROUNDIE_SENSOR_BATTERY_ABSENT: return "battery absent";
    case ROUNDIE_SENSOR_UNCALIBRATED: return "gauge unverified";
    }
    return "unknown";
}

static const char *bus_state_name(roundie_sensor_state_t state)
{
    if (state == ROUNDIE_SENSOR_NOT_FOUND) {
        return "--";
    }
    if (state == ROUNDIE_SENSOR_COMM_ERROR) {
        return "ERR";
    }
    return "OK";
}

#if CONFIG_ROUNDIE_DEV_TIME_SYNC
static void clock_diagnostic(sensor_state_t *shared, const char *id)
{
    portENTER_CRITICAL(&shared->lock);
    roundie_board_t *board = shared->board_ready ? shared->board : NULL;
    portEXIT_CRITICAL(&shared->lock);
    /* Zero sync count and time before the board is published. */
    roundie_wall_clock_status_t clock;
    roundie_wall_clock_status(&clock);
    bool wall_valid = clock.valid;
    uint32_t sync_count = clock.sync_count;
    int64_t sync_at_us = clock.sync_at_us;
    struct timeval before = {0};
    struct timeval after = {0};
    roundie_clock_sample_t sample = {.wall_valid = wall_valid};
    roundie_rtc_sample_t rtc;
    sample.mono_before_us = esp_timer_get_time();
    int before_status = gettimeofday(&before, NULL);
    roundie_board_rtc_read(board, &rtc);
    int after_status = gettimeofday(&after, NULL);
    sample.mono_after_us = esp_timer_get_time();
    sample.wall_before_us = (int64_t)before.tv_sec * 1000000 + before.tv_usec;
    sample.wall_after_us = (int64_t)after.tv_sec * 1000000 + after.tv_usec;
    sample.rtc_seconds = -1;
    bool decoded = roundie_rtc_unix_seconds(&rtc.time, &sample.rtc_seconds);
    sample.rtc_valid = decoded && rtc.state == ROUNDIE_SENSOR_VALID;
    sample.oscillator_stopped = rtc.oscillator_stopped;
    sample.read_ok = rtc.error == ESP_OK && before_status == 0 && after_status == 0;
    roundie_clock_offset_t offset = roundie_clock_offset(&sample);
    int os = (rtc.state == ROUNDIE_SENSOR_VALID || rtc.state == ROUNDIE_SENSOR_INVALID) ?
             rtc.oscillator_stopped : -1;
    char response[512];
    int length = snprintf(response, sizeof(response),
        "\n!RT1 %s DIAG state=%d os=%d rtc=%" PRId64 " err=%d valid=%d"
        " wb=%" PRId64 " wa=%" PRId64 " mb=%" PRId64 " ma=%" PRId64
        " usable=%d lo=%" PRId64 " hi=%" PRId64 " sync=%" PRIu32 " at=%" PRId64 "\n",
        id, (int)rtc.state, os, sample.rtc_seconds, (int)rtc.error, wall_valid,
        sample.wall_before_us, sample.wall_after_us, sample.mono_before_us,
        sample.mono_after_us, offset.usable, offset.lower_us, offset.upper_us,
        sync_count, sync_at_us);
    if (length > 0 && (size_t)length < sizeof(response)) {
        if (usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100)) != length) {
            ESP_LOGW(TAG, "Clock diagnostic transport write failed");
        }
    }
}

static void time_command(sensor_state_t *shared,
                          const roundie_time_frame_t *frame)
{
    roundie_time_command_t command;
    const char *result = roundie_time_parse(frame, &command);
    if (strcmp(result, "OK") == 0 && command.diagnostic) {
        /* Strictly read-only: bypass GET's legacy recovery synchronization,
         * cached status publication, SET, NVS and restart paths. */
        clock_diagnostic(shared, command.id);
        return;
    }
    if (strcmp(result, "OK") == 0 && command.zone) {
        /* TZ [rule]: set when a rule is given, then report the active rule. */
        if (command.zone_rule[0] != '\0' && roundie_local_time_set_zone(command.zone_rule) != ESP_OK) {
            result = "ZONE";
        }
        char active[ROUNDIE_TIME_ZONE_CAPACITY];
        roundie_local_time_zone(active);
        char reply[96];
        int length = snprintf(reply, sizeof(reply), "\n!RT1 %s %s zone=%s\n", command.id, result, active);
        if (length > 0 && (size_t)length < sizeof(reply)) {
            usb_serial_jtag_write_bytes(reply, (size_t)length, pdMS_TO_TICKS(100));
        }
        return;
    }
    if (command.restart && !roundie_ota_restart_allowed()) {
        result = "OTA_BUSY";
    }
    roundie_rtc_sample_t rtc;
    esp_err_t error = ESP_OK;
    portENTER_CRITICAL(&shared->lock);
    roundie_board_t *board = shared->board_ready ? shared->board : NULL;
    portEXIT_CRITICAL(&shared->lock);
    /* SET, then a fresh RTC status, also on failure (roundie_wall_clock.c). */
    result = roundie_wall_clock_request(board, result, command.set, command.seconds, &rtc, &error);
    uint32_t sync_count = 0;
    bool wall_valid = roundie_wall_clock_valid(&sync_count);
    portENTER_CRITICAL(&shared->lock);
    shared->rtc = rtc;
    portEXIT_CRITICAL(&shared->lock);
    int64_t rtc_seconds = -1;
    if (rtc.state == ROUNDIE_SENSOR_VALID) {
        roundie_rtc_unix_seconds(&rtc.time, &rtc_seconds);
    }
    int os = (rtc.state == ROUNDIE_SENSOR_VALID || rtc.state == ROUNDIE_SENSOR_INVALID) ?
             rtc.oscillator_stopped : -1;
    char response[192];
    int length = snprintf(response, sizeof(response),
                          "\n!RT1 %s %s state=%d os=%d rtc=%" PRId64
                          " wall=%" PRId64 " err=%d\n",
                          command.id, result, (int)rtc.state, os, rtc_seconds,
                          wall_valid ? (int64_t)time(NULL) : INT64_C(-1), (int)error);
    if (length > 0 && (size_t)length < sizeof(response)) {
        /* Enqueue one contiguous record under the driver's TX mutex. Logs use
         * this same driver, so they cannot be inserted inside the response.
         * Bulk TX also avoids one USB packet per byte in the pinned VFS. */
        if (usb_serial_jtag_write_bytes(response, (size_t)length,
                                         pdMS_TO_TICKS(100)) != length) {
            ESP_LOGW(TAG, "Time response transport write failed");
        }
    }
    if (command.restart && strcmp(result, "OK") == 0) {
        /* Dedicated retention test, not a general command interpreter. */
        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
        vTaskDelay(pdMS_TO_TICKS(100));
        roundie_boot_planned_restart();
        roundie_restart_planned();
    }
}
#endif

#if CONFIG_ROUNDIE_DEV_TIME_SYNC || CONFIG_ROUNDIE_RECOVERY_USB
static void poll_time_commands(int serial_fd, sensor_state_t *shared,
                                roundie_time_frame_t *frame, int64_t *started_us)
{
    int64_t now = esp_timer_get_time();
    if (frame->used > 0 && now - *started_us > 2000000) {
        frame->discard = true; /* Never execute a suffix of an expired frame. */
    }
    char bytes[256];
    ssize_t count = read(serial_fd, bytes, sizeof(bytes)); /* vfs-ok: /dev/secondary */
    for (ssize_t i = 0; i < count; i++) {
        if (frame->used == 0) {
            *started_us = now;
        }
        if (roundie_time_feed(frame, bytes[i])) {
            if (frame->used > 0 || frame->discard) {
#if CONFIG_ROUNDIE_RECOVERY_USB
                if (strncmp(frame->line, "!RS1 ", 5) == 0) {
                    roundie_recovery_command(frame->line, frame->discard);
                } else
#endif
#if CONFIG_ROUNDIE_DEV_POWER
                if (strncmp(frame->line, "!RW1 ", 5) == 0) {
                    roundie_power_command(frame->line, frame->discard);
                } else
                if (strncmp(frame->line, "!RG1 ", 5) == 0) {
                    roundie_gauge_command(shared->board_ready ? shared->board : NULL,
                                          frame->line, frame->discard);
                } else
#endif
#if CONFIG_ROUNDIE_DEV_OTA
                if (strncmp(frame->line, "!RO1 ", 5) == 0) {
                    roundie_ota_command(frame->line, frame->discard);
                } else
#endif
#if CONFIG_ROUNDIE_DEV_NETWORK
                if (strncmp(frame->line, "!RN1 ", 5) == 0) {
                    roundie_network_console(frame->line, frame->discard);
                } else
#endif
#if CONFIG_ROUNDIE_DEV_AUDIO
                if (strncmp(frame->line, "!RA1 ", 5) == 0) {
                    roundie_audio_command(frame->line, frame->discard);
                } else
#endif
#if CONFIG_ROUNDIE_DEV_ELF
                /* /storage lines belong to io_worker; never wait for it. */
                if (strncmp(frame->line, "!RP1 ", 5) == 0 || strncmp(frame->line, "!RF1 ", 5) == 0 ||
                    strncmp(frame->line, "!RE1 ", 5) == 0) {
                    roundie_io_worker_forward(frame->line, frame->discard);
                } else
#endif
                {
#if CONFIG_ROUNDIE_DEV_TIME_SYNC
                    time_command(shared, frame);
#else
                    (void)shared;
#endif
                }
            }
            *frame = (roundie_time_frame_t){0};
        }
    }
}
#endif

/* E5b: system_worker sleeps until a USB line arrives, a wake, or its next
 * deadline: the 5 s sensor sample, or the heartbeat. The heartbeat bounds the
 * sleep for what has no wake: its task watchdog (CONFIG_ESP_TASK_WDT_TIMEOUT_S),
 * BootGuard's ticks and persistence sync, and the OTA claim release. While the
 * boot check, an OTA transfer, a deferred Safe Mode restart or a power command
 * or sleep is in progress it polls every SYSTEM_BUSY_MS, as before E5b.
 *
 * E5b.1: SYSTEM_HEARTBEAT_MS applies only until BootGuard is STABLE, whose
 * operational-stability transition is a tick here. Afterwards nothing above
 * needs it: the BootGuard latch is only changed by this worker (recovery
 * commands, the power worker, the OTA verdict) and synced in the same pass,
 * OTA work runs in busy mode, and the 5 s sensor sample wakes the worker well
 * inside the 10 s watchdog. SYSTEM_IDLE_HEARTBEAT_MS is therefore that sample
 * period, so a STABLE idle system wakes this worker once per sample. */
#define SYSTEM_HEARTBEAT_MS 1000
#define SYSTEM_IDLE_HEARTBEAT_MS 5000
#define SYSTEM_BUSY_MS 10
static int system_wake_fd = -1;

#if CONFIG_ROUNDIE_POWER
/* Any task, no lock held. Before the worker's eventfd exists it does nothing;
 * the worker polls once at the top of its loop. Only the power manager wakes
 * the worker; without it USB input and the deadlines remain. */
static void system_worker_wake(void)
{
    if (system_wake_fd >= 0) {
        uint64_t one = 1;
        (void)write(system_wake_fd, &one, sizeof(one)); /* vfs-ok: eventfd */
    }
}
#endif

static void system_worker_wake_init(void)
{
    esp_vfs_eventfd_config_t config = ESP_VFS_EVENTD_CONFIG_DEFAULT();
    config.max_fds = 1;
    esp_err_t error = esp_vfs_eventfd_register(&config);
    if (error == ESP_OK) {
        system_wake_fd = eventfd(0, 0);
    }
    if (system_wake_fd < 0) {
        /* Without it the worker keeps the 10 ms poll of before E5b. */
        ESP_LOGE(TAG, "System worker wake: %s", esp_err_to_name(error == ESP_OK ? ESP_FAIL : error));
        return;
    }
#if CONFIG_ROUNDIE_POWER
    roundie_power_set_worker_wake(system_worker_wake);
#endif
}

/* Blocks up to wait_ms for USB input (serial_fd, -1: none) or a wake. */
static void system_worker_wait(int serial_fd, uint32_t wait_ms)
{
    if (system_wake_fd < 0) {
        vTaskDelay(pdMS_TO_TICKS(SYSTEM_BUSY_MS));
        return;
    }
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(system_wake_fd, &readable);
    int highest = system_wake_fd;
    if (serial_fd >= 0) {
        FD_SET(serial_fd, &readable);
        if (serial_fd > highest) {
            highest = serial_fd;
        }
    }
    struct timeval timeout = {
        .tv_sec = (time_t)(wait_ms / 1000U),
        .tv_usec = (suseconds_t)((wait_ms % 1000U) * 1000U),
    };
    int ready = select(highest + 1, &readable, NULL, NULL, &timeout);
    if (ready > 0 && FD_ISSET(system_wake_fd, &readable)) {
        uint64_t count;
        (void)read(system_wake_fd, &count, sizeof(count)); /* vfs-ok: eventfd, resets it */
    }
}

static void sensor_worker(void *argument)
{
    sensor_state_t *shared = argument;
    roundie_sensor_state_t last_rtc = shared->rtc.state;
    roundie_sensor_state_t last_battery = shared->battery.state;
    bool first_battery = true;
    uint16_t last_voltage = 0;
    uint16_t last_soc = 0;
#if defined(CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH) && CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH > 0
    roundie_gauge_restore_t gauge_restore = {0};
#endif
#if CONFIG_ROUNDIE_DEV_TIME_SYNC || CONFIG_ROUNDIE_RECOVERY_USB
    /* Secondary VFS RX requires its standard interrupt driver. One RX owner,
     * no extra task or per-command transport allocation. */
    usb_serial_jtag_driver_config_t usb_config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_config.tx_buffer_size = 512; /* One complete uncertainty diagnostic. */
#if CONFIG_ROUNDIE_DEV_OTA || CONFIG_ROUNDIE_RECOVERY_USB
    /* The pinned ISR drops bytes if its RX ring is full, and TX cannot enqueue
     * a record larger than its ring. Hold one whole RO1 request/response;
     * the host uses stop-and-wait, never pipelines while Flash work runs. */
    usb_config.rx_buffer_size = 2048;
    usb_config.tx_buffer_size = 2048;
#endif
    /* In storage mode the internal PHY belongs to USB-OTG: no USB Serial/JTAG
     * driver, no RT1/RO1/RS1/RP1 service. A restart brings both back. */
    const bool storage_mode = roundie_storage_mode_active();
    esp_err_t usb_error = storage_mode ? ESP_OK : usb_serial_jtag_driver_install(&usb_config);
    int serial_fd = -1;
    if (storage_mode) {
        ESP_LOGI(TAG, "USB Serial/JTAG services off in storage mode");
    } else if (usb_error == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
        usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_LF);
        serial_fd = open("/dev/secondary", O_RDWR | O_NONBLOCK); /* vfs-ok: /dev/secondary */
    } else {
        ESP_LOGE(TAG, "Development RTC USB driver: %s", esp_err_to_name(usb_error));
    }
    roundie_time_frame_t frame = {0};
    int64_t started_us = 0;
    ESP_LOGI(TAG, "Development RTC protocol RT1 %s",
             serial_fd >= 0 ? "enabled on USB Serial/JTAG" : "unavailable");
    if (serial_fd < 0 && !storage_mode) {
        roundie_boot_diag_safe_site(ROUNDIE_SAFE_SITE_SERIAL);
        roundie_boot_enter_safe(ROUNDIE_SAFE_CORE);
        roundie_ota_gui_health(false);
        ESP_LOGE(TAG, "USB recovery unavailable; no new-image confirmation, ROM recovery required");
    }
#endif
    /* This worker alone serves USB recovery, OTA and packages. A stall must
     * reset into BootGuard, not silently remove those paths. */
    esp_err_t watchdog_error = esp_task_wdt_add(NULL);
    if (watchdog_error != ESP_OK) {
        ESP_LOGE(TAG, "System worker watchdog: %s", esp_err_to_name(watchdog_error));
    }
    roundie_watchdog_gap_subscribed(ROUNDIE_WATCHDOG_GAP_SYSTEM);
    system_worker_wake_init();
#if CONFIG_ROUNDIE_APP_RUNTIME
    roundie_restart_set_flush(settings_flush);
#endif
    int64_t next_sample_us = esp_timer_get_time() + 5000000;
    int64_t next_health_log_us = esp_timer_get_time() + 300000000;
    bool busy = true;
    bool stable = false;
#if CONFIG_ROUNDIE_APP_RUNTIME
    bool admission = false;
#endif
    for (;;) {
        if (watchdog_error == ESP_OK) {
            esp_task_wdt_reset();
            roundie_watchdog_gap_fed(ROUNDIE_WATCHDOG_GAP_SYSTEM);
        }
        uint32_t wait_ms = SYSTEM_BUSY_MS;
        int64_t until_sample_ms = (next_sample_us - esp_timer_get_time()) / 1000;
        if (!busy) {
            wait_ms = stable ? SYSTEM_IDLE_HEARTBEAT_MS : SYSTEM_HEARTBEAT_MS;
            if (until_sample_ms < (int64_t)wait_ms) {
                wait_ms = until_sample_ms > SYSTEM_BUSY_MS ? (uint32_t)until_sample_ms : SYSTEM_BUSY_MS;
            }
        }
#if CONFIG_ROUNDIE_DEV_TIME_SYNC || CONFIG_ROUNDIE_RECOVERY_USB
        system_worker_wait(serial_fd, wait_ms);
#else
        system_worker_wait(-1, wait_ms);
#endif
        roundie_ota_poll(esp_timer_get_time());
        roundie_ota_status_t ota_health;
        roundie_ota_snapshot(&ota_health);
        if (ota_health.boot_checked && !ota_health.boot_passed && !roundie_recovery_active()) {
            roundie_boot_enter_safe(ROUNDIE_SAFE_GUI);
        }
        busy = !ota_health.boot_checked || ota_health.phase != ROUNDIE_OTA_IDLE;
#if CONFIG_ROUNDIE_APP_RUNTIME
        /* The OTA claim (OTA BEGIN) ends when the OTA manager is idle again. */
        if (roundie_storage_claim_ota_active() && ota_health.phase == ROUNDIE_OTA_IDLE) {
            roundie_storage_claim_ota_release();
        }
#endif
        busy = roundie_recovery_poll(esp_timer_get_time()) || busy;
#if CONFIG_ROUNDIE_POWER
        /* May sleep this worker. io_worker owns the /storage writers and is
         * parked at a chunk boundary before sleep (bounded wait). Returns after
         * wake with the watchdog restarted. */
        busy = roundie_power_worker_poll(esp_timer_get_time()) || busy;
#endif
        roundie_boot_status_t boot_state;
        roundie_boot_status(&boot_state);
        stable = boot_state.stage == ROUNDIE_BOOT_STABLE;
#if CONFIG_ROUNDIE_APP_RUNTIME
        /* E5b.1: every input of the admission policy (BootGuard stage, OTA
         * phase and claim, USB storage mode) changes in this worker, so it
         * wakes io_worker on a change instead of io_worker polling for it. */
        bool admitted = roundie_app_runtime_allowed();
        if (admitted != admission) {
            admission = admitted;
            roundie_io_worker_wake();
        }
#endif
#if CONFIG_ROUNDIE_DEV_TIME_SYNC || CONFIG_ROUNDIE_RECOVERY_USB
        if (serial_fd >= 0) {
            poll_time_commands(serial_fd, shared, &frame, &started_us);
        }
#endif
        if (esp_timer_get_time() >= next_health_log_us) {
            ESP_LOGI(TAG,
                     "Health SRAM free/largest %zu/%zu, PSRAM free/largest %zu/%zu, LCD errors %u",
                     heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                     atomic_load(&gui_lcd_errors));
            next_health_log_us = esp_timer_get_time() + 300000000;
        }
#if CONFIG_ROUNDIE_APP_RUNTIME
        /* On the change's wake, not at the next sample: a restart may follow. */
        if (!roundie_recovery_active()) {
            (void)settings_persist(esp_timer_get_time());
        }
#endif
        if (esp_timer_get_time() < next_sample_us) {
            continue;
        }
        next_sample_us = esp_timer_get_time() + 5000000;
        portENTER_CRITICAL(&shared->lock);
        bool ready = shared->board_ready;
        portEXIT_CRITICAL(&shared->lock);
        if (!ready || roundie_recovery_active()) {
            continue;
        }
        roundie_rtc_sample_t rtc;
        roundie_battery_sample_t battery;
        roundie_board_rtc_read(shared->board, &rtc);
        roundie_board_battery_read(shared->board, &battery);
        power4_publish(&battery);
        roundie_wall_clock_poll(&rtc);
        if (rtc.state != last_rtc) {
            ESP_LOGI(TAG, "RTC %s, OS=%u, error=%s",
                     sensor_state_name(rtc.state), rtc.oscillator_stopped,
                     esp_err_to_name(rtc.error));
            last_rtc = rtc.state;
        }
        if (battery.state != last_battery) {
            ESP_LOGI(TAG, "Gauge %s, present=%u, initialized=%u, error=%s",
                     sensor_state_name(battery.state), battery.battery_present,
                     battery.initialized, esp_err_to_name(battery.error));
            last_battery = battery.state;
        }
        if (battery.voltage_valid) {
            /* Safe Mode cause diagnostics: kept at most once a minute. */
            int64_t rtc_unix = 0;
            if (rtc.state != ROUNDIE_SENSOR_VALID || !roundie_rtc_unix_seconds(&rtc.time, &rtc_unix)) {
                rtc_unix = 0;
            }
            roundie_boot_diag_battery(battery.voltage_mv, battery.current_valid ? battery.current_ma : 0,
                                      battery.soc_valid ? battery.soc_percent : 0, battery.battery_flags,
                                      battery.temperature_valid ? battery.temperature_deci_c : 0, rtc_unix,
                                      esp_timer_get_time());
        }
        if (battery.voltage_valid &&
            (first_battery || abs((int)battery.voltage_mv - last_voltage) >= 50 ||
             (battery.soc_valid && abs((int)battery.soc_percent - last_soc) >= 5))) {
            if (battery.soc_valid) {
                ESP_LOGI(TAG, "Battery %u mV, gauge SoC %u%% (accuracy unverified), flags=0x%04x, op=0x%04x",
                         battery.voltage_mv, battery.soc_percent,
                         battery.battery_flags, battery.operation_flags);
            } else {
                ESP_LOGI(TAG, "Battery %u mV, gauge SoC unavailable, flags=0x%04x, op=0x%04x",
                         battery.voltage_mv, battery.battery_flags,
                         battery.operation_flags);
            }
            last_voltage = battery.voltage_mv;
            last_soc = battery.soc_percent;
            first_battery = false;
        }
        portENTER_CRITICAL(&shared->lock);
        shared->rtc = rtc;
        shared->battery = battery;
        portEXIT_CRITICAL(&shared->lock);
#if defined(CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH)
        roundie_gauge_service_sample(shared->board, &battery, esp_timer_get_time());
#endif
#if defined(CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH) && CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH > 0
        /* The gauge lost its RAM (battery removed): its Design Capacity is
         * back at the OTP default. One initialization per loss, never over a
         * configured capacity (docs/bringup.md). FCC is the learned value
         * kept in NVS when its record is valid, else the design value. Blocks
         * this worker for up to about 7 s, so not during an OTA transfer or
         * the first minute. */
        roundie_ota_status_t ota_now;
        roundie_ota_snapshot(&ota_now);
        bool gauge_ready = battery.initialized && ota_now.phase == ROUNDIE_OTA_IDLE &&
                           esp_timer_get_time() >= 60000000;
        if (roundie_gauge_restore_due(&gauge_restore, CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH,
                                      battery.battery_present, gauge_ready, battery.design_valid,
                                      battery.design_mah)) {
            roundie_gauge_capacity_t capacity;
            uint16_t full_mah = CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH;
            esp_err_t gauge_error = roundie_board_gauge_capacity_read(shared->board, &capacity);
            if (gauge_error == ESP_OK) {
                full_mah = roundie_gauge_service_restore_full(&capacity, CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH);
                gauge_error = roundie_board_gauge_capacity_set(
                    shared->board, CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH, full_mah, &capacity);
            }
            roundie_gauge_restore_done(&gauge_restore, gauge_error);
            ESP_LOGW(TAG, "Gauge capacity restore %" PRIu32 ": %u -> %d mAh, FCC %u, %s, step %u",
                     gauge_restore.attempts, battery.design_mah,
                     CONFIG_ROUNDIE_GAUGE_DESIGN_CAPACITY_MAH, full_mah, esp_err_to_name(gauge_error),
                     capacity.step);
        }
#endif
    }
}

static void update_sensor_labels(gui_state_t *state)
{
    roundie_ota_status_t ota;
    roundie_ota_snapshot(&ota);
    if (ota.initialized) {
        lv_label_set_text_fmt(state->ota_label, "%s %s %s (%d)",
                              ota.running.label, roundie_ota_image_state_name(ota.running.state),
                              roundie_ota_phase_name(ota.phase), (int)ota.last_error);
    } else {
        lv_label_set_text(state->ota_label, "OTA unavailable in this layout");
    }
    roundie_rtc_sample_t rtc;
    roundie_battery_sample_t battery;
    portENTER_CRITICAL(&sensors.lock);
    rtc = sensors.rtc;
    battery = sensors.battery;
    portEXIT_CRITICAL(&sensors.lock);
    uint32_t sync_count = 0;
    bool wall_valid = roundie_wall_clock_valid(&sync_count);

    lv_label_set_text_fmt(state->i2c_label, "I2C  Touch %s  RTC %s  Gauge %s",
                          state->touch_available ? "OK" : "--",
                          bus_state_name(rtc.state), bus_state_name(battery.state));

    if ((rtc.state == ROUNDIE_SENSOR_VALID || !BOARD_HAS_RTC) && wall_valid) {
        time_t now = time(NULL);
        struct tm utc;
        gmtime_r(&now, &utc);
        lv_label_set_text_fmt(state->rtc_label,
                              "Synced UTC %04d-%02d-%02d %02d:%02d:%02d",
                              utc.tm_year + 1900, utc.tm_mon + 1,
                              utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
    } else if (rtc.state == ROUNDIE_SENSOR_INVALID && rtc.oscillator_stopped) {
        lv_label_set_text(state->rtc_label, "RTC invalid: oscillator stopped");
    } else {
        lv_label_set_text_fmt(state->rtc_label, "Time unsynced: %s",
                              sensor_state_name(rtc.state));
    }
    if (battery.voltage_valid) {
        if (battery.soc_valid) {
            lv_label_set_text_fmt(state->battery_label, "Gauge SoC %u%%  %u mV",
                                  battery.soc_percent, battery.voltage_mv);
        } else {
            lv_label_set_text_fmt(state->battery_label,
                                  "Battery %u mV  SoC unverified",
                                  battery.voltage_mv);
        }
    } else {
        lv_label_set_text_fmt(state->battery_label, "Battery: %s",
                              sensor_state_name(battery.state));
    }
    if (battery.battery_present && battery.error == ESP_OK) {
        lv_label_set_text_fmt(state->battery_detail_label, "%s%s  %s",
                              battery.discharging ? "Discharging" : "Charge/idle",
                              battery.sleeping ? " (sleep)" : "",
                              battery.initialized ? "estimate" : "gauge unverified");
    } else {
        lv_label_set_text(state->battery_detail_label, "");
    }
}

static uint32_t lv_tick_now(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

#if !DISPLAY_SCALED
static roundie_gui_exp_t exp_counters;
#if CONFIG_ROUNDIE_EXP_COHERENCE
/* examples/rep4_diag_elf/coherence.c draws frames of one colour, alternately
 * red and blue; green is only in pixels outside a submitted rectangle. */
#define EXP_RED 0xF800U
#define EXP_BLUE 0x001FU
#define EXP_GREEN 0x07E0U
/* The part a partial submit does not touch: once it shows below EXP_LOWER_Y,
 * red or blue there is an old frame's content. */
#define EXP_MAGENTA 0xF81FU
#define EXP_LOWER_Y 200
static unsigned exp_seen;
static bool exp_lower_kept;

/* The pixels of one area as LVGL rendered them, before the byte swap. */
static void exp_scan(const lv_area_t *area, const uint8_t *pixels)
{
    const uint16_t *row = (const uint16_t *)(const void *)pixels;
    int32_t width = lv_area_get_width(area);
    static const int32_t columns[] = {100, 180, 260};
    for (int32_t y = area->y1; y <= area->y2; y++, row += width) {
        for (unsigned i = 0; i < 3; i++) {
            if (columns[i] < area->x1 || columns[i] > area->x2) {
                continue;
            }
            uint16_t color = row[columns[i] - area->x1];
            exp_seen |= color == EXP_RED ? 1U : color == EXP_BLUE ? 2U : color == EXP_GREEN ? 4U : 0U;
            if (y >= EXP_LOWER_Y) {
                exp_lower_kept = exp_lower_kept || color == EXP_MAGENTA;
                if (exp_lower_kept && (color == EXP_RED || color == EXP_BLUE)) {
                    exp_seen |= 8U;
                }
            }
        }
    }
}
#endif

static void exp_refresh_ready(void)
{
#if CONFIG_ROUNDIE_EXP_COHERENCE
    if (exp_seen != 0) {
        exp_counters.refreshes++;
        exp_counters.mixed += (exp_seen & 3U) == 3U;
        exp_counters.foreign += (exp_seen & 4U) != 0;
        exp_counters.stale += (exp_seen & 8U) != 0;
        exp_seen = 0;
    }
#endif
}

static bool lcd_transfer_done(void *user_context)
{
    gui_state_t *state = user_context;
    int64_t done_us = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&state->dma_lock);
    state->dma_done_us = done_us;
    state->dma_completions++;
    portEXIT_CRITICAL_ISR(&state->dma_lock);
    BaseType_t higher_priority_woken = pdFALSE;
    vTaskNotifyGiveFromISR(state->gui_task, &higher_priority_woken);
    /* IDF v6.1's SPI panel IO discards the color callback's bool return, and
     * the board passes it through.
     * Request the deferred ISR-exit switch here, otherwise a blocked GUI may
     * wait until the next 100 Hz tick for every strip. DMA already completed;
     * the existing GUI wait callback still controls buffer reuse. */
    portYIELD_FROM_ISR(higher_priority_woken);
    return higher_priority_woken == pdTRUE;
}

static void wait_for_display(lv_display_t *display)
{
    gui_state_t *state = lv_display_get_user_data(display);
    int64_t started = esp_timer_get_time();
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000)) > 0) {
        portENTER_CRITICAL(&state->dma_lock);
        int64_t done_us = state->dma_done_us;
        portEXIT_CRITICAL(&state->dma_lock);
        uint32_t dma_us = (uint32_t)(done_us - state->transfer_started_us);
        uint32_t wait_us = (uint32_t)(esp_timer_get_time() - started);
        state->work.done++;
        state->work.last_done_id = state->transfer_id;
        state->work.carry_done += state->transfer_iteration_id != state->iteration_id;
        state->work.dma_us += dma_us;
        state->work.wait_us += wait_us;
        if (dma_us > state->work.dma_max_us) {
            state->work.dma_max_us = dma_us;
        }
        if (wait_us > state->work.wait_max_us) {
            state->work.wait_max_us = wait_us;
        }
        state->transfer_pending = false;
        state->completed_transfers++;
        return;
    }
    state->transfer_errors++;
    ESP_LOGE(TAG, "LCD transfer completion timeout (%u)",
             state->transfer_errors);
    /* LVGL would otherwise reuse a buffer that SPI DMA may still own. */
    roundie_boot_diag_restart_site(ROUNDIE_RESTART_SITE_LCD_TIMEOUT, esp_timer_get_time());
    esp_restart();
    abort();
}

static void flush_display(lv_display_t *display, const lv_area_t *area,
                          uint8_t *pixels)
{
    roundie_input_latency_flush();
    gui_state_t *state = lv_display_get_user_data(display);
    if (state->display_fault) {
        lv_display_flush_ready(display);
        return;
    }
    if (state->transfer_pending) {
        state->transfer_errors++;
        ESP_LOGE(TAG, "LCD flush requested while previous transfer is pending");
        roundie_boot_diag_restart_site(ROUNDIE_RESTART_SITE_LCD_FLUSH, esp_timer_get_time());
        esp_restart();
        abort();
    }
    state->transfer_pending = true;
    state->transfer_started_us = esp_timer_get_time();
    state->transfer_iteration_id = state->iteration_id;
    state->transfer_id++;
    state->work.last_submit_id = state->transfer_id;
    state->work.flushes++;
    state->work.pixels += (uint32_t)lv_area_get_size(area);
#if CONFIG_ROUNDIE_EXP_COHERENCE
    exp_scan(area, pixels);
#endif
#if ROUNDIE_BOARD_DISPLAY_SWAP_RGB565
    /* LVGL stores RGB565 in CPU byte order; the panel expects MSB first. */
    lv_draw_sw_rgb565_swap(pixels, lv_area_get_size(area));
#endif
    int64_t driver_started_us = esp_timer_get_time();
    uint32_t swap_us = (uint32_t)(driver_started_us - state->transfer_started_us);
    state->work.swap_us += swap_us;
    if (swap_us > state->work.submit_swap_max_us) {
        state->work.submit_swap_max_us = swap_us;
    }
    esp_err_t error = roundie_board_display_draw(state->board,
                                                 area->x1, area->y1,
                                                 area->x2 + 1, area->y2 + 1,
                                                 pixels);
    int64_t submitted_us = esp_timer_get_time();
    uint32_t driver_us = (uint32_t)(submitted_us - driver_started_us);
    state->work.driver_us += driver_us;
    if (driver_us > state->work.submit_driver_max_us) {
        state->work.submit_driver_max_us = driver_us;
    }
    uint32_t submit_us = (uint32_t)(submitted_us - state->transfer_started_us);
    state->work.submit_us += submit_us;
    if (submit_us > state->work.submit_max_us) {
        state->work.submit_max_us = submit_us;
    }
    if (error != ESP_OK) {
        state->transfer_pending = false;
        state->display_fault = true;
        state->transfer_errors++;
        ESP_LOGE(TAG, "LCD transfer enqueue failed (%u): %s",
                 state->transfer_errors, esp_err_to_name(error));
        lv_display_flush_ready(display);
    }
}
#else
static const roundie_scale_geometry_t scale_geometry = {
    .logical_width = CANVAS_WIDTH,
    .logical_height = CANVAS_HEIGHT,
    .physical_width = DISPLAY_WIDTH,
    .physical_height = DISPLAY_HEIGHT,
    .align = ROUNDIE_BOARD_DISPLAY_ALIGN,
};
static uint16_t scale_columns[DISPLAY_WIDTH];

static bool lcd_chunk_done(void *user_context)
{
    gui_state_t *state = user_context;
    int64_t done_us = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&state->dma_lock);
    /* Chunks complete in submission order. A chunk queued behind another one
     * starts on the bus when the previous one is done. */
    int64_t started_us = state->chunk_submitted_us[(state->dma_completions + 1U) % 2U];
    if (started_us < state->dma_done_us) {
        started_us = state->dma_done_us;
    }
    uint32_t busy_us = (uint32_t)(done_us - started_us);
    state->dma_busy_us += busy_us;
    if (busy_us > state->dma_busy_max_us) {
        state->dma_busy_max_us = busy_us;
    }
    state->dma_done_us = done_us;
    state->dma_completions++;
    portEXIT_CRITICAL_ISR(&state->dma_lock);
    BaseType_t higher_priority_woken = pdFALSE;
    vTaskNotifyGiveFromISR(state->gui_task, &higher_priority_woken);
    /* Same deferred ISR-exit switch as the direct path. */
    portYIELD_FROM_ISR(higher_priority_woken);
    return higher_priority_woken == pdTRUE;
}

/* GUI task: moves finished-chunk counters into this iteration's work. */
static void collect_chunks(gui_state_t *state)
{
    portENTER_CRITICAL(&state->dma_lock);
    uint32_t completions = state->dma_completions;
    uint64_t busy_us = state->dma_busy_us;
    uint32_t busy_max_us = state->dma_busy_max_us;
    state->dma_busy_max_us = 0;
    portEXIT_CRITICAL(&state->dma_lock);
    uint32_t finished = completions - state->collected_completions;
    state->collected_completions = completions;
    state->work.done += finished;
    state->work.last_done_id = completions;
    state->work.dma_us += busy_us - state->collected_busy_us;
    state->collected_busy_us = busy_us;
    if (busy_max_us > state->work.dma_max_us) {
        state->work.dma_max_us = busy_max_us;
    }
    state->completed_transfers += finished;
}

/* Blocks the GUI task until chunk number target has finished. */
static void wait_for_chunks(gui_state_t *state, uint32_t target)
{
    int64_t started_us = esp_timer_get_time();
    while (true) {
        portENTER_CRITICAL(&state->dma_lock);
        uint32_t completions = state->dma_completions;
        portEXIT_CRITICAL(&state->dma_lock);
        if ((int32_t)(completions - target) >= 0) {
            break;
        }
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000)) == 0) {
            state->transfer_errors++;
            ESP_LOGE(TAG, "LCD transfer completion timeout (%u)", state->transfer_errors);
            /* The scaler would otherwise reuse a buffer that DMA may still own. */
            roundie_boot_diag_restart_site(ROUNDIE_RESTART_SITE_LCD_TIMEOUT, esp_timer_get_time());
            esp_restart();
            abort();
        }
    }
    uint32_t wait_us = (uint32_t)(esp_timer_get_time() - started_us);
    state->work.wait_us += wait_us;
    if (wait_us > state->work.wait_max_us) {
        state->work.wait_max_us = wait_us;
    }
    collect_chunks(state);
}

/* After the last strip of a refresh, LVGL calls this before rendering again. */
static void wait_for_scaled_display(lv_display_t *display)
{
    gui_state_t *state = lv_display_get_user_data(display);
    wait_for_chunks(state, (uint32_t)state->transfer_id);
}

/* Scales each LVGL strip once into a free panel chunk and queues it. The
 * strip buffer is free on return, so LVGL renders the next strip while the
 * chunk transfers; only the last strip of a refresh keeps flushing set. */
static void flush_scaled(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    roundie_input_latency_flush();
    gui_state_t *state = lv_display_get_user_data(display);
    if (state->display_fault) {
        state->carry.active = false;
        lv_display_flush_ready(display);
        return;
    }
    int64_t started_us = esp_timer_get_time();
    state->work.flushes++;
    state->work.pixels += (uint32_t)lv_area_get_size(area);
    roundie_scale_plan_t plan;
    if (!roundie_scale_plan(&scale_geometry, &state->carry, area->x1, area->y1,
                            area->x2, area->y2, &plan)) {
        state->carry.active = false;
        state->transfer_errors++;
        ESP_LOGE(TAG, "Scaled flush (%" PRId32 ",%" PRId32 ")-(%" PRId32 ",%" PRId32
                 ") breaks panel alignment (%u)", area->x1, area->y1, area->x2, area->y2,
                 state->transfer_errors);
        lv_display_flush_ready(display);
        return;
    }
    bool send = plan.send_y2 >= plan.send_y1;
    uint32_t chunk = (uint32_t)state->transfer_id + 1U;
    uint16_t *output = NULL;
    if (send) {
        /* The buffer was last used by chunk - 2. */
        wait_for_chunks(state, chunk - 2U);
        output = state->scale_output[chunk % 2U];
    }
    int64_t scale_started_us = esp_timer_get_time();
    roundie_scale_strip(&scale_geometry, &plan, scale_columns, (const uint16_t *)pixels,
                        output, state->scale_carry_pixels, ROUNDIE_BOARD_DISPLAY_SWAP_RGB565 != 0);
    roundie_scale_update_carry(&plan, &state->carry);
    int64_t scaled_us = esp_timer_get_time();
    uint32_t scale_us = (uint32_t)(scaled_us - scale_started_us);
    state->work.scale_us += scale_us;
    if (send) {
        uint32_t width = (uint32_t)(plan.x2 - plan.x1 + 1);
        uint32_t rows = (uint32_t)(plan.send_y2 - plan.send_y1 + 1);
        portENTER_CRITICAL(&state->dma_lock);
        state->chunk_submitted_us[chunk % 2U] = scaled_us;
        portEXIT_CRITICAL(&state->dma_lock);
        esp_err_t error = roundie_board_display_draw(state->board, plan.x1, plan.send_y1,
                                                     plan.x2 + 1, plan.send_y2 + 1, output);
        int64_t submitted_us = esp_timer_get_time();
        uint32_t driver_us = (uint32_t)(submitted_us - scaled_us);
        state->work.driver_us += driver_us;
        if (driver_us > state->work.submit_driver_max_us) {
            state->work.submit_driver_max_us = driver_us;
        }
        if (error != ESP_OK) {
            state->carry.active = false;
            state->display_fault = true;
            state->transfer_errors++;
            ESP_LOGE(TAG, "LCD transfer enqueue failed (%u): %s",
                     state->transfer_errors, esp_err_to_name(error));
            lv_display_flush_ready(display);
            return;
        }
        state->transfer_id = chunk;
        state->work.last_submit_id = chunk;
        state->work.chunks++;
        state->work.scaled_pixels += (uint64_t)width * rows;
    }
    uint32_t submit_us = (uint32_t)(esp_timer_get_time() - started_us);
    state->work.submit_us += submit_us;
    if (submit_us > state->work.submit_max_us) {
        state->work.submit_max_us = submit_us;
    }
    if (!lv_display_flush_is_last(display)) {
        lv_display_flush_ready(display);
    }
}
#endif

static void display_event(lv_event_t *event)
{
    gui_state_t *state = lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_INVALIDATE_AREA) {
#if DISPLAY_SCALED
        /* Rounder: every area's panel rectangle starts and ends aligned. */
        lv_area_t *rounded = lv_event_get_invalidated_area(event);
        roundie_scale_round(&scale_geometry, &rounded->x1, &rounded->y1, &rounded->x2, &rounded->y2);
#endif
        const lv_area_t *area = lv_event_get_param(event);
        uint32_t pixels = (uint32_t)lv_area_get_size(area);
        state->work.invalidations++;
        state->work.invalid_pixels += pixels;
        state->work.full_invalidations += pixels == CANVAS_WIDTH * CANVAS_HEIGHT;
    } else if (code == LV_EVENT_REFR_START) {
        state->refresh_started_us = esp_timer_get_time();
    } else if (code == LV_EVENT_RENDER_START) {
#if CONFIG_ROUNDIE_APP_RUNTIME
        roundie_launcher_exp_render_start();
#endif
        state->render_started_us = esp_timer_get_time();
        state->work.layout_us += (uint64_t)(state->render_started_us - state->refresh_started_us);
    } else if (code == LV_EVENT_RENDER_READY) {
        exp_refresh_ready();
        state->work.render_us += (uint64_t)(esp_timer_get_time() - state->render_started_us);
    }
}

static void read_touch(lv_indev_t *device, lv_indev_data_t *data)
{
    roundie_input_latency_read();
    gui_state_t *state = lv_indev_get_user_data(device);
    bool pressed = false;
    uint16_t x = state->last_x;
    uint16_t y = state->last_y;
    if (esp_timer_get_time() < state->touch_retry_after_us) {
        data->state = LV_INDEV_STATE_RELEASED;
        data->point.x = x;
        data->point.y = y;
        return;
    }
    esp_err_t error = roundie_board_touch_read(state->board, &pressed, &x, &y);
    if (error != ESP_OK && error != ESP_ERR_NOT_FOUND) {
        if (!state->touch_error_logged) {
            ESP_LOGE(TAG, "Touch read failed: %s", esp_err_to_name(error));
            state->touch_error_logged = true;
        }
        state->touch_retry_after_us = esp_timer_get_time() + 5000000;
    } else if (error == ESP_OK) {
        state->touch_error_logged = false;
    }
#if DISPLAY_SCALED
    /* The board reports panel coordinates; LVGL works on the canvas. */
    if (pressed) {
        x = (uint16_t)roundie_scale_touch(x, CANVAS_WIDTH, DISPLAY_WIDTH);
        y = (uint16_t)roundie_scale_touch(y, CANVAS_HEIGHT, DISPLAY_HEIGHT);
    }
#endif
#if CONFIG_ROUNDIE_POWER
    /* Touches that turn the screen on, or arrive while it is off, never
     * reach applications or the launcher. */
    if (!roundie_power_gui_touch(esp_timer_get_time(), pressed)) {
        pressed = false;
    }
#endif
    if (pressed) {
        state->last_x = x;
        state->last_y = y;
    }
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point.x = state->last_x;
    data->point.y = state->last_y;
    if (pressed != state->was_pressed) {
        ESP_LOGI(TAG, "Touch %s at (%u,%u)", pressed ? "press" : "release",
                 state->last_x, state->last_y);
        state->was_pressed = pressed;
        if (pressed) {
            lv_label_set_text_fmt(state->touch_label, "Touch %u, %u", x, y);
        } else {
            lv_label_set_text(state->touch_label, "Touch released");
        }
    }
}

/* E5b.1, GUI task: whether LVGL must keep reading touch: a touch interrupt
 * awaits its read, a press is tracked until its release, or the power policy
 * withholds a touch until it ends. A scroll throw after the release is an
 * LVGL animation and needs no reads. */
static bool touch_in_progress(gui_state_t *state, lv_indev_t *input)
{
    if (roundie_board_touch_active(state->board)) {
        return true;
    }
    if (lv_indev_get_state(input) == LV_INDEV_STATE_PRESSED) {
        return true;
    }
#if CONFIG_ROUNDIE_POWER
    if (roundie_power_gui_touch_held()) {
        return true;
    }
#endif
    return false;
}

static int64_t earliest(int64_t first, int64_t second)
{
    return first < second ? first : second;
}

/* E5b.1: a GUI wait longer than GUI_WATCHDOG_WAIT_MS leaves the task watchdog
 * and rejoins it on wake. */
static void gui_watchdog(bool subscribe)
{
    esp_err_t error = subscribe ? esp_task_wdt_add(NULL) : esp_task_wdt_delete(NULL);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "GUI watchdog %s: %s", subscribe ? "add" : "delete", esp_err_to_name(error));
        roundie_boot_diag_restart_site(ROUNDIE_RESTART_SITE_GUI_WATCHDOG, esp_timer_get_time());
        esp_restart();
        abort();
    }
    if (subscribe) {
        roundie_watchdog_gap_subscribed(ROUNDIE_WATCHDOG_GAP_GUI);
    }
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, int y,
                            lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_width(label, 270);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, y);
    return label;
}

static void close_color_field(lv_event_t *event)
{
    lv_obj_delete(lv_event_get_target_obj(event));
}

/* 30, 60, 100, 30 ... percent; GUI task. */
static void step_backlight(gui_state_t *state)
{
    uint8_t next_percent = 30;
    if (state->brightness_percent < 60) {
        next_percent = 60;
    } else if (state->brightness_percent < 100) {
        next_percent = 100;
    }
    esp_err_t error = roundie_board_backlight_set(state->board, next_percent);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Backlight change: %s", esp_err_to_name(error));
        return;
    }
    state->brightness_percent = next_percent;
    lv_label_set_text_fmt(state->brightness_label, "Backlight %u%%",
                          next_percent);
}

static void cycle_backlight(lv_event_t *event)
{
    step_backlight(lv_event_get_user_data(event));
}

#if CONFIG_ROUNDIE_APP_RUNTIME
/* Battery for quick settings and the watch faces. */
static bool quick_battery(uint8_t *percent, bool *charging)
{
    portENTER_CRITICAL(&sensors.lock);
    roundie_battery_sample_t battery = sensors.battery;
    portEXIT_CRITICAL(&sensors.lock);
    /* UNCALIBRATED with a valid percent is a PMIC's estimate (roundie_board.h);
     * an uninitialized gauge reports no valid percent. */
    bool readable = battery.state == ROUNDIE_SENSOR_VALID || battery.state == ROUNDIE_SENSOR_UNCALIBRATED;
    if (!readable || !battery.battery_present || !battery.soc_valid || battery.soc_percent > 100) {
        return false;
    }
    *percent = (uint8_t)battery.soc_percent;
    *charging = battery.charging;
    return true;
}

/* WatchFaceHost data: fresh local time from the RTC-backed clock. */
static const roundie_watchface_gui_platform_t face_gui = {
    roundie_local_time_sample, roundie_local_time_zone, quick_battery,
};
#endif

#if CONFIG_ROUNDIE_APP_RUNTIME && CONFIG_ROUNDIE_POWER
/* Quick settings on Home (docs/quick-settings.md). */
static gui_state_t *quick_state;

static uint8_t quick_brightness(bool cycle)
{
    if (cycle) {
        step_backlight(quick_state);
    }
    return quick_state->brightness_percent;
}

static const roundie_launcher_quick_t quick_settings = {
    quick_battery, quick_brightness, roundie_power_gui_screen_off, roundie_power_gui_sleep,
};
#endif

static void show_color_field(lv_event_t *event)
{
    const uint32_t *color = lv_event_get_user_data(event);
    lv_obj_t *screen = lv_obj_get_parent(lv_event_get_target_obj(event));
    lv_obj_t *field = lv_obj_create(screen);
    lv_obj_set_size(field, CANVAS_WIDTH, CANVAS_HEIGHT);
    lv_obj_set_pos(field, 0, 0);
    lv_obj_set_style_radius(field, 0, 0);
    lv_obj_set_style_border_width(field, 0, 0);
    lv_obj_set_style_pad_all(field, 0, 0);
    lv_obj_set_style_bg_opa(field, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(field, lv_color_hex(*color), 0);
    lv_obj_remove_flag(field, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(field, close_color_field, LV_EVENT_CLICKED, NULL);
}

static void make_color_swatches(lv_obj_t *parent)
{
    static const uint32_t colors[] = {0xff3030, 0x30dd66, 0x368dff, 0xffffff};
    for (size_t index = 0; index < 4; index++) {
        lv_obj_t *swatch = lv_obj_create(parent);
        lv_obj_set_size(swatch, 45, 12);
        lv_obj_set_style_radius(swatch, 2, 0);
        lv_obj_set_style_border_width(swatch, 0, 0);
        lv_obj_set_style_pad_all(swatch, 0, 0);
        lv_obj_set_style_bg_color(swatch, lv_color_hex(colors[index]), 0);
        lv_obj_align(swatch, LV_ALIGN_TOP_MID,
                     (int)index * 49 - 74, 296);
        lv_obj_remove_flag(swatch, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(swatch, show_color_field, LV_EVENT_CLICKED,
                            (void *)&colors[index]);
    }
}

/* E5b.1: a spinner animates only while its screen is shown. This screen
 * stays alive behind the watch face and launcher, and its animation would
 * keep LVGL's timer due every refresh period on a static display. */
static void spinner_follow_screen(lv_event_t *event)
{
    lv_obj_t *screen = lv_event_get_current_target(event);
    lv_obj_t *spinner = lv_event_get_user_data(event);
    if (lv_screen_active() == screen) {
        lv_spinner_set_anim_duration(spinner, lv_spinner_get_anim_duration(spinner));
    } else {
        lv_anim_delete(spinner, NULL);
    }
}

static void make_screen(gui_state_t *state,
                        const roundie_board_status_t *status,
                        uint32_t flash_bytes, size_t psram_bytes)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x101b2b), 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    if (roundie_recovery_active()) {
        roundie_boot_status_t boot;
        roundie_boot_status(&boot);
        roundie_ota_status_t ota;
        roundie_ota_snapshot(&ota);
        make_label(screen, "ROUNDIE", 48, lv_color_hex(0xffffff));
        make_label(screen, "SAFE MODE", 86, lv_color_hex(0xffcc66));
        make_label(screen, "Recovery mode active", 130, lv_color_hex(0xffffff));
        lv_obj_t *reason = make_label(screen, "", 165, lv_color_hex(0xc3d2e2));
        lv_label_set_text_fmt(reason, "Reason: %s\nFirmware: %s\nOTA: %s / %s",
            roundie_boot_reason_name(boot.reason), esp_app_get_description()->version,
            ota.running.label, roundie_ota_image_state_name(ota.running.state));
        make_label(screen, "Connect USB for diagnostics", 260, lv_color_hex(0xffffff));
        return;
    }

    lv_obj_t *title = make_label(screen, "ROUNDIE", 24, lv_color_hex(0xffffff));
    lv_label_set_text_fmt(title, "ROUNDIE / %s", esp_app_get_description()->version);
    state->ota_label = make_label(screen, "OTA startup", 54, lv_color_hex(0x9eb8d0));
    lv_obj_set_style_text_font(state->ota_label, LV_FONT_DEFAULT, 0);

    size_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t internal_largest =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);

    lv_obj_t *memory = make_label(screen, "", 87, lv_color_hex(0xe1ecf6));
    lv_label_set_text_fmt(memory,
                          "Flash %" PRIu32 " MB   PSRAM %zu MB\n"
                          "SRAM %zu / %zu KiB\n"
                          "PSRAM %zu / %zu KiB",
                          flash_bytes / (1024U * 1024U),
                          psram_bytes / (1024U * 1024U),
                          internal_free / 1024U, internal_largest / 1024U,
                          psram_free / 1024U, psram_largest / 1024U);

    state->i2c_label = make_label(screen, "", 153, lv_color_hex(0xb6dce6));
    lv_label_set_text_fmt(state->i2c_label, "I2C  Touch %s  RTC %s  Gauge %s",
                          status->touch == ESP_OK ? "OK" : "ERR",
                          status->rtc == ESP_OK ? "OK" : "ERR",
                          status->gauge == ESP_OK ? "OK" : "ERR");
    state->rtc_label = make_label(screen, "Time unsynced", 178,
                                  lv_color_hex(0xc3d2e2));
    state->battery_label = make_label(screen, "Battery: reading", 204,
                                      lv_color_hex(0xc3d2e2));
    state->battery_detail_label = make_label(screen, "", 226,
                                             lv_color_hex(0x9eb8d0));
    state->touch_label = make_label(screen, "Touch to test", 246,
                                    lv_color_hex(0xffffff));
    lv_obj_t *brightness_button = lv_button_create(screen);
    lv_obj_set_size(brightness_button, 145, 30);
    lv_obj_align(brightness_button, LV_ALIGN_TOP_MID, 0, 265);
    lv_obj_add_event_cb(brightness_button, cycle_backlight, LV_EVENT_CLICKED,
                        state);
    state->brightness_label = lv_label_create(brightness_button);
    lv_label_set_text(state->brightness_label, "Backlight 60%");
    lv_obj_center(state->brightness_label);
    make_color_swatches(screen);

    lv_obj_t *spinner = lv_spinner_create(screen);
    lv_obj_set_size(spinner, 25, 25);
    lv_obj_align(spinner, LV_ALIGN_BOTTOM_MID, 0, -12);
    /* The Safe Mode switch rebuilds this screen: drop the old spinner's. */
    while (lv_obj_remove_event_cb(screen, spinner_follow_screen) != 0) {
    }
    lv_obj_add_event_cb(screen, spinner_follow_screen, LV_EVENT_SCREEN_LOADED, spinner);
    lv_obj_add_event_cb(screen, spinner_follow_screen, LV_EVENT_SCREEN_UNLOADED, spinner);
    if (lv_screen_active() != screen) {
        lv_anim_delete(spinner, NULL);
    }
}

static void headless_recovery(void)
{
    roundie_boot_enter_safe(ROUNDIE_SAFE_GUI);
    roundie_ota_gui_health(false);
    ESP_LOGW(TAG, "Headless Safe Mode: existing USB worker remains available");
    /* Keep app_main's stack alive: registered LCD callbacks may refer to it.
     * No display buffer is reused or freed while DMA might own it. */
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void app_main(void)
{
    const esp_app_desc_t *description = esp_app_get_description();
    roundie_restart_init();
    roundie_heap_audit_start();
    roundie_elf_crash_boot();
    roundie_elf_crash_firmware(description->app_elf_sha256);
    roundie_elf_crash_report_t crash;
    const bool crash_recorded = roundie_elf_crash_last(&crash) && crash.fault;
    /* A panic or watchdog reset whose own crash record (fresh: no earlier
     * boot read it) places the fault in the loaded application blocks that
     * image instead of entering Safe Mode (docs/safe-mode.md, "Application
     * faults"); BootGuard also matches the record's ELF digest with the image
     * it saw launched. */
    const roundie_reset_class_t reset_class = roundie_boot_reset_class();
    const uint8_t *fault_digest = roundie_elf_crash_attributed_digest(
        reset_class == ROUNDIE_RESET_PANIC || reset_class == ROUNDIE_RESET_WATCHDOG);
    roundie_boot_begin(reset_class, description->app_elf_sha256, fault_digest);
    roundie_boot_diag_begin(esp_reset_reason(), description->app_elf_sha256);
    if (crash_recorded) {
        uint32_t elf_pc = 0;
        int section = crash.loaded ? roundie_elf_crash_locate(&crash.context, crash.details.pc, &elf_pc) : -1;
        ESP_LOGW(TAG, "Previous panic: pc=0x%08" PRIx32 " cause=%" PRIu32 " vaddr=0x%08" PRIx32
                 " application=%u instance=%" PRIu32 " elf_section=%d elf_pc=0x%08" PRIx32 " (RS1 CRASH)",
                 crash.details.pc, crash.details.exccause, crash.details.excvaddr, crash.loaded,
                 crash.context.instance, section, elf_pc);
    }
    roundie_recovery_health_init();
    ESP_LOGI(TAG, "Firmware %s %s, built %s %s, IDF %s",
             description->project_name, description->version,
             description->date, description->time, description->idf_ver);
    char elf_hash[65] = {0};
    esp_app_get_elf_sha256(elf_hash, sizeof(elf_hash));
    ESP_LOGI(TAG, "Firmware ELF SHA-256 prefix: %s", elf_hash);
    roundie_ota_diagnostics_init();
    esp_err_t nvs_error = nvs_flash_init();
    ESP_LOGI(TAG, "NVS initialization: %s; no erase fallback", esp_err_to_name(nvs_error));
    roundie_boot_persistence_init(nvs_error == ESP_OK);
    roundie_recovery_store_crash(esp_reset_reason(), description->app_elf_sha256);
    /* Diagnostic ring of reset reasons; never read by BootGuard. */
    roundie_boot_history_record(nvs_error == ESP_OK);
    roundie_local_time_init(nvs_error == ESP_OK, roundie_wall_clock_valid);
    roundie_elf_set_firmware_version(esp_app_get_description()->version);
    roundie_boot_status_t boot;
    roundie_boot_status(&boot);
    ESP_LOGI(TAG, "BootGuard reset=%lu retained=%u failures=%lu safe=%u reason=%s trial=%u fault_remaining=%lu",
        (unsigned long)boot.reset, boot.retained_valid, (unsigned long)boot.failures, boot.safe,
        roundie_boot_reason_name(boot.reason), boot.trial, (unsigned long)boot.fault_remaining);
    if (boot.fault_app[0] != '\0') {
        ESP_LOGW(TAG, "Previous session failed with package %s loaded", boot.fault_app);
    }
    if (boot.app_blocked && !boot.safe) {
        ESP_LOGW(TAG, "Package %s faulted and is blocked until it is updated, removed or unblocked", boot.fault_app);
    }
    /* One-shot request, read and cleared here so any failure returns to normal
     * mode. Only a planned software restart outside Safe Mode starts it. */
    const bool storage_mode = roundie_storage_mode_begin(
        boot.reset == ROUNDIE_RESET_SOFTWARE && !boot.safe, description->app_elf_sha256);
    if (storage_mode) {
        ESP_LOGW(TAG, "USB storage mode: the USB PHY belongs to the storage drive; applications are inhibited");
    }
    roundie_ota_status_t startup_ota;
    roundie_ota_snapshot(&startup_ota);
    if (roundie_boot_fault_step(startup_ota.running.state == ESP_OTA_IMG_VALID)) {
        roundie_boot_status(&boot);
        ESP_LOGW(TAG, "BOUNDED BOOT TEST: VALID incomplete startup; remaining=%lu; software restart",
            (unsigned long)boot.fault_remaining);
        vTaskDelay(pdMS_TO_TICKS(100));
        roundie_restart_planned();
        abort();
    }
    if (!roundie_recovery_active() && !roundie_storage_diagnostics()) {
        roundie_boot_enter_safe(ROUNDIE_SAFE_STORAGE);
    }
    roundie_boot_stage(ROUNDIE_BOOT_CORE);
    /* The sole serial/sensor owner starts independently of board and GUI.
     * Until board_ready is published it only services USB/OTA/recovery. */
    TaskHandle_t sensor_task = NULL;
    roundie_wall_clock_init(BOARD_HAS_RTC);
    /* RP1 adds nested validation/hash/VFS calls. Budget 12 KiB, then observe
     * the worker high-water mark through RP1 instead of assuming host stacks
     * establish the Xtensa call-chain margin. */
    /* io_worker takes over /storage from the main task (docs/storage-io.md). */
    esp_err_t io_error = roundie_io_worker_start();
    if (io_error != ESP_OK) {
        roundie_boot_enter_safe(ROUNDIE_SAFE_CORE);
        ESP_LOGE(TAG, "io_worker creation failed: %s; /storage lines answer BUSY", esp_err_to_name(io_error));
    }
    if (xTaskCreate(sensor_worker, "system_worker", 12288, &sensors, 4, &sensor_task) != pdPASS) {
        roundie_boot_diag_safe_site(ROUNDIE_SAFE_SITE_SYSTEM_WORKER);
        roundie_boot_enter_safe(ROUNDIE_SAFE_CORE);
        ESP_LOGE(TAG, "System worker creation failed; USB recovery unavailable, ROM recovery required");
        roundie_ota_startup_failed();
        return;
    }
    if (roundie_recovery_skip_gui()) {
        headless_recovery();
    }
    roundie_boot_stage(ROUNDIE_BOOT_GUI);

    uint32_t flash_bytes = 0;
    esp_err_t error = esp_flash_get_size(NULL, &flash_bytes);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Flash size query: %s", esp_err_to_name(error));
    }
    size_t psram_bytes = esp_psram_get_size();
    ESP_LOGI(TAG, "Detected flash %" PRIu32 " bytes, PSRAM %zu bytes",
             flash_bytes, psram_bytes);
    ESP_LOGI(TAG, "Internal free %zu, largest %zu; PSRAM free %zu, largest %zu",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

    roundie_board_t *board = NULL;
    roundie_board_status_t status;
    error = roundie_recovery_active() ? roundie_board_start_recovery(&board, &status) :
        roundie_board_start(&board, &status);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Bring-up stopped: %s", esp_err_to_name(error));
        headless_recovery();
    }

#if CONFIG_ROUNDIE_AUDIO
    /* Speaker output: normal mode only; a failure leaves audio off and changes nothing else. */
    if ((ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_SPEAKER) != 0 &&
        !roundie_recovery_active() && !storage_mode) {
        if (roundie_audio_init(board) == ESP_OK) {
            roundie_elf_audio4_configure(); /* section 12.6 */
            microphone_load();                 /* section 7.1: before any client */
            roundie_elf_audio_in4_configure(); /* section 12.8 */
        }
    }
#endif
#if CONFIG_ROUNDIE_NETWORK
    /* Normal mode only: never in Safe Mode or USB storage mode. */
    if (!roundie_recovery_active() && !storage_mode) {
        (void)roundie_network_init();
    }
#endif
    /* Startup samples remain private until the complete board is published. */
    roundie_rtc_sample_t initial_rtc;
    roundie_battery_sample_t initial_battery;
    roundie_board_rtc_read(board, &initial_rtc);
    roundie_board_battery_read(board, &initial_battery);
    roundie_elf_power4_configure(power4_features());
    power4_publish(&initial_battery);
#if CONFIG_ROUNDIE_POWER
    /* ABI 4 display service (section 12.3); power_gui.c reports its state. */
    const roundie_elf_display_config_t display4 = {
        CANVAS_WIDTH, CANVAS_HEIGHT, (ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_ROUND_DISPLAY) != 0,
        (ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_EMISSIVE_DISPLAY) != 0, true,
    };
    roundie_elf_display4_configure(&display4);
#endif
    /* ABI 4 input service (section 12.4): the launcher's application surface
     * reports the pointer. */
    roundie_elf_input4_configure(CANVAS_WIDTH, CANVAS_HEIGHT);
    /* ABI 4 ui service (section 12.2): widgets through the app UI bridge. */
    roundie_elf_ui4_configure(CANVAS_WIDTH, CANVAS_HEIGHT);
    /* Package resources (resource_load): io_worker reads them. */
    roundie_elf_draw4_set_resource_reader(roundie_packages_resource_read);
    roundie_elf_draw4_configure(CANVAS_WIDTH, CANVAS_HEIGHT);
    /* ABI 4 random service (section 12.13): the hardware generator. */
    roundie_elf_random4_configure(esp_fill_random);
#if CONFIG_ROUNDIE_APP_RUNTIME
    deadline_start();
#endif
    if (!roundie_recovery_active() && !storage_mode) {
        motion4_start(board);
    }
    ESP_LOGI(TAG, "RTC startup: %s, OS=%u, error=%s",
             sensor_state_name(initial_rtc.state), initial_rtc.oscillator_stopped,
             esp_err_to_name(initial_rtc.error));
    ESP_LOGI(TAG, "Gauge startup: %s, present=%u, %u mV, SoC valid=%u (%u%%), error=%s",
             sensor_state_name(initial_battery.state), initial_battery.battery_present,
             initial_battery.voltage_mv, initial_battery.soc_valid,
             initial_battery.soc_percent, esp_err_to_name(initial_battery.error));
    if (initial_battery.error == ESP_OK && initial_battery.battery_present) {
        roundie_boot_history_battery(initial_battery.voltage_mv);
    }
    roundie_wall_clock_start(&initial_rtc);

    lv_init();
    lv_tick_set_cb(lv_tick_now);
    gui_state_t state = {
        .board = board,
        .gui_task = xTaskGetCurrentTaskHandle(),
        .dma_lock = portMUX_INITIALIZER_UNLOCKED,
        .brightness_percent = 60,
        .touch_available = status.touch == ESP_OK,
    };
#if DISPLAY_SCALED
    error = roundie_board_display_set_draw_done(board, lcd_chunk_done, &state);
#else
    error = roundie_board_display_set_draw_done(board, lcd_transfer_done, &state);
#endif
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "LCD callback registration: %s", esp_err_to_name(error));
        headless_recovery();
    }

#if DISPLAY_SCALED
    /* LVGL renders canvas strips into one internal buffer, which is free again
     * when flush_scaled returns; two DMA chunks of DISPLAY_STRIP_LINES panel
     * rows alternate on the bus. The canvas strip is as tall as the worst-case
     * chunk (narrow areas get taller strips) allows. */
    const size_t chunk_pixels = (size_t)DISPLAY_WIDTH * DISPLAY_STRIP_LINES;
    uint32_t render_rows = CANVAS_HEIGHT;
    while (render_rows > 0 &&
           roundie_scale_max_output(&scale_geometry, CANVAS_WIDTH * render_rows) > chunk_pixels) {
        render_rows--;
    }
    if (render_rows < 3) {
        ESP_LOGE(TAG, "%u-line LCD chunks are too small to scale the canvas",
                 (unsigned)DISPLAY_STRIP_LINES);
        headless_recovery();
    }
    const size_t buffer_bytes = (size_t)CANVAS_WIDTH * render_rows * 2;
    void *draw_buffer = heap_caps_malloc(buffer_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    void *draw_buffer_second = NULL;
    for (unsigned i = 0; i < 2; i++) {
        state.scale_output[i] = heap_caps_malloc(chunk_pixels * 2,
                                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    }
    state.scale_carry_pixels = heap_caps_malloc(DISPLAY_WIDTH * 2,
                                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (draw_buffer == NULL || state.scale_output[0] == NULL || state.scale_output[1] == NULL ||
        state.scale_carry_pixels == NULL) {
        ESP_LOGE(TAG, "No internal memory for scaled LCD buffers");
        headless_recovery();
    }
    roundie_scale_columns(&scale_geometry, scale_columns);
    ESP_LOGI(TAG, "LVGL PARTIAL RGB565 %ux%u canvas, %" PRIu32 " lines (%zu bytes) scaled to "
             "%ux%u panel, 2 x %u-line DMA chunks",
             (unsigned)CANVAS_WIDTH, (unsigned)CANVAS_HEIGHT, render_rows, buffer_bytes,
             (unsigned)DISPLAY_WIDTH, (unsigned)DISPLAY_HEIGHT, (unsigned)DISPLAY_STRIP_LINES);
#else
    const size_t buffer_bytes = DISPLAY_WIDTH * DISPLAY_STRIP_LINES * 2;
    void *draw_buffer = heap_caps_malloc(buffer_bytes,
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (draw_buffer == NULL) {
        ESP_LOGE(TAG, "No internal DMA memory for %zu-byte LVGL buffer",
                 buffer_bytes);
        headless_recovery();
    }
    void *draw_buffer_second = NULL;
    unsigned buffer_count = 1;
#if CONFIG_ROUNDIE_LCD_DOUBLE_BUFFER
    draw_buffer_second = heap_caps_malloc(buffer_bytes,
                                          MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (draw_buffer_second == NULL) {
        heap_caps_free(draw_buffer);
        ESP_LOGE(TAG, "No internal DMA memory for second %zu-byte LVGL buffer",
                 buffer_bytes);
        headless_recovery();
    }
    buffer_count = 2;
#endif
    ESP_LOGI(TAG, "LVGL PARTIAL RGB565: %u x %u lines, %zu bytes each, internal DMA",
             buffer_count, DISPLAY_STRIP_LINES, buffer_bytes);
#endif

    state.display = lv_display_create(CANVAS_WIDTH, CANVAS_HEIGHT);
    if (state.display == NULL) {
        ESP_LOGE(TAG, "LVGL display allocation failed");
        headless_recovery();
    }
    lv_display_set_color_format(state.display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_user_data(state.display, &state);
    lv_display_add_event_cb(state.display, display_event, LV_EVENT_ALL, &state);
#if DISPLAY_SCALED
    lv_display_set_flush_cb(state.display, flush_scaled);
    lv_display_set_flush_wait_cb(state.display, wait_for_scaled_display);
#else
    lv_display_set_flush_cb(state.display, flush_display);
    lv_display_set_flush_wait_cb(state.display, wait_for_display);
#endif
    lv_display_set_buffers(state.display, draw_buffer, draw_buffer_second, buffer_bytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    /* A board without touch gets no pointer device; the UI still renders. */
    const bool use_touch = (ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_TOUCH) != 0 &&
                           !roundie_recovery_active();
    lv_indev_t *input = NULL;
    if (use_touch) {
        input = lv_indev_create();
    }
    if (input == NULL && use_touch) {
        ESP_LOGE(TAG, "LVGL input allocation failed");
        headless_recovery();
    }
    if (input != NULL) {
        lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(input, state.display);
        lv_indev_set_user_data(input, &state);
        lv_indev_set_read_cb(input, read_touch);
    }
    make_screen(&state, &status, flash_bytes, psram_bytes);
    roundie_ui_gui_bind();
#if CONFIG_ROUNDIE_APP_RUNTIME
    if (!roundie_recovery_active()) {
        roundie_launcher_gui_bind();
        roundie_watchface_gui_bind(&face_gui);
    }
#endif
    bool recovery_screen = roundie_recovery_active();
    if (!recovery_screen) {
        update_sensor_labels(&state);
    }
#if CONFIG_ROUNDIE_POWER
    if (!recovery_screen) {
        roundie_power_gui_bind(board, &state.brightness_percent, esp_timer_get_time());
#if CONFIG_ROUNDIE_APP_RUNTIME
        quick_state = &state;
        roundie_launcher_gui_set_quick_settings(&quick_settings);
#endif
    }
#endif
#if CONFIG_ROUNDIE_APP_RUNTIME
    if (!recovery_screen && (ROUNDIE_BOARD_CAPABILITIES & ROUNDIE_BOARD_CAP_MICROPHONE) != 0) {
        roundie_launcher_gui_set_microphone(microphone_switch, roundie_audio_capture_active);
    }
#if CONFIG_ROUNDIE_NETWORK
    if (!recovery_screen && !storage_mode) {
        roundie_launcher_gui_set_network(network_switch);
    }
#endif
#endif

    if (storage_mode) {
        roundie_storage_screen_start(esp_timer_get_time());
    }
    error = roundie_board_backlight_set(board, 60);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Backlight start: %s", esp_err_to_name(error));
    }
    /* V1 (P1 step 4, docs/storage-io.md): the GUI above the executor (2) and
     * io_worker (1), below system_worker (4). */
    vTaskPrioritySet(NULL, GUI_PRIORITY);
    error = esp_task_wdt_add(NULL);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "GUI watchdog registration: %s", esp_err_to_name(error));
        headless_recovery();
    }
    roundie_watchdog_gap_subscribed(ROUNDIE_WATCHDOG_GAP_GUI);
    gui_wake_semaphore = xSemaphoreCreateBinary();
    if (gui_wake_semaphore == NULL) {
        ESP_LOGE(TAG, "GUI wake semaphore: no memory");
        headless_recovery();
    }
    transition_semaphore = xSemaphoreCreateBinary();
    if (transition_semaphore == NULL) {
        ESP_LOGE(TAG, "UI transition semaphore: no memory");
        headless_recovery();
    }
    roundie_ui_set_gui_wake(gui_wake);
    roundie_gui_set_wake(gui_wake);
    roundie_ota_set_gui_wake(gui_wake);
    roundie_ui_set_transition_wait(transition_block, transition_done);
#if CONFIG_ROUNDIE_APP_RUNTIME
    roundie_launcher_set_gui_wake(gui_wake);
    roundie_launcher_set_gui_wake_from_isr(gui_wake_isr);
    roundie_watchface_set_gui_wake(gui_wake);
    roundie_elf_power4_set_gui_wake(gui_wake);
    roundie_elf_draw4_set_gui_wake(gui_wake);
#endif
    /* E5b.1: with interrupts for every input, LVGL reads touch only while a
     * touch is in progress; otherwise GUI_POLL_MS polls touch and BOOT. */
    bool inputs_interrupt = roundie_board_set_input_wake(board, gui_wake_from_isr);
    lv_timer_t *touch_timer = NULL;
    if (input != NULL && inputs_interrupt) {
        touch_timer = lv_indev_get_read_timer(input);
    }
    ESP_LOGI(TAG, "GUI input: %s", touch_timer != NULL ? "interrupts" : "polled");
#if CONFIG_ROUNDIE_POWER
    roundie_power_set_gui_wake(gui_wake);
#endif
    portENTER_CRITICAL(&sensors.lock);
    sensors.board = board;
    sensors.rtc = initial_rtc;
    sensors.battery = initial_battery;
    sensors.board_ready = true;
    portEXIT_CRITICAL(&sensors.lock);
    roundie_wall_clock_publish();
    bool health_sent = false;
    int64_t self_test_at_us = esp_timer_get_time() + 1000000;
    int64_t next_ui_update_us = esp_timer_get_time() + 1000000;
    int64_t expected_wake_us = 0;
    while (true) {
        int64_t iteration_at = esp_timer_get_time();
        roundie_input_latency_pass();
        uint32_t wake_us = expected_wake_us > 0 && iteration_at > expected_wake_us ?
            (uint32_t)(iteration_at - expected_wake_us) : 0;
#if CONFIG_ROUNDIE_DEV_PACKAGES
        roundie_stall_gui_mark(iteration_at, wake_us);
#endif
#if CONFIG_ROUNDIE_POWER
        portENTER_CRITICAL(&state.dma_lock);
        bool dma_idle = state.dma_completions == (uint32_t)state.transfer_id;
        portEXIT_CRITICAL(&state.dma_lock);
        if (!roundie_power_gui_poll(iteration_at, dma_idle, roundie_gui_bench_active() || storage_mode)) {
            /* Parked for light sleep: no LVGL or LCD work until resumed. */
            error = esp_task_wdt_reset();
            if (error != ESP_OK) {
                ESP_LOGE(TAG, "GUI watchdog feed: %s", esp_err_to_name(error));
                roundie_boot_diag_restart_site(ROUNDIE_RESTART_SITE_GUI_WATCHDOG, esp_timer_get_time());
                esp_restart();
                abort();
            }
            roundie_watchdog_gap_fed(ROUNDIE_WATCHDOG_GAP_GUI);
            /* The resume (a phase change) wakes it (E5b.1: no timeout). */
            gui_watchdog(false);
            (void)xSemaphoreTake(gui_wake_semaphore, portMAX_DELAY);
            gui_watchdog(true);
            expected_wake_us = 0;
            continue;
        }
#endif
        memset(&state.work, 0, sizeof(state.work));
        state.iteration_id++;
        if (state.display_fault) {
            roundie_boot_enter_safe(ROUNDIE_SAFE_GUI);
        }
        static roundie_ui_status_t ui_before;
        roundie_ui_status(&ui_before);
        roundie_ui_gui_batch(roundie_gui_batch());
        roundie_ui_gui_pump();
#if CONFIG_ROUNDIE_APP_RUNTIME
        roundie_launcher_gui_pump(roundie_recovery_active());
#endif
        if (storage_mode) {
            roundie_storage_screen_poll(iteration_at);
        }
        roundie_ui_display_progress(state.completed_transfers, state.transfer_errors);
        static roundie_ui_status_t app_ui;
        roundie_ui_status(&app_ui);
        uint32_t pump_us = (uint32_t)(esp_timer_get_time() - iteration_at);
        uint32_t applied = app_ui.generation == ui_before.generation && app_ui.applied >= ui_before.applied ?
            app_ui.applied - ui_before.applied : app_ui.applied;
        if (roundie_recovery_active() && !recovery_screen && app_ui.generation == 0) {
            if (input != NULL) {
                lv_indev_enable(input, false);
            }
            if (touch_timer != NULL) {
                lv_timer_pause(touch_timer);
                touch_timer = NULL; /* Safe Mode: polled from here on */
            }
            lv_obj_clean(lv_screen_active());
            make_screen(&state, &status, flash_bytes, psram_bytes);
            recovery_screen = true;
        }
        if (!recovery_screen && roundie_gui_bench_due()) {
            lv_obj_invalidate(lv_screen_active());
        }
        /* Decided before the handler, so its next-timer time is exact; a
         * release thus costs one more pass, LV_DEF_REFR_PERIOD later. */
        if (touch_timer != NULL) {
            if (touch_in_progress(&state, input)) {
                lv_timer_resume(touch_timer);
            } else {
                lv_timer_pause(touch_timer);
            }
        }
        static roundie_ota_status_t update;
        roundie_ota_snapshot(&update);
        roundie_update_screen(state.display, !recovery_screen &&
            (update.phase == ROUNDIE_OTA_RECEIVING || update.phase == ROUNDIE_OTA_VERIFYING ||
             /* A failed activation ends the update: show the menu again. */
             (update.phase == ROUNDIE_OTA_ACTIVATION_PENDING && update.last_error == ESP_OK)));
        int64_t handler_at = esp_timer_get_time();
        uint32_t next_timer_ms = lv_timer_handler();
        uint32_t handler_us = (uint32_t)(esp_timer_get_time() - handler_at);
        roundie_heap_audit_gui_poll();
        if (!health_sent && esp_timer_get_time() >= self_test_at_us) {
            /* A liveness check of this boot, not the 64 KiB floor. */
            bool memory_ok = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 16384 &&
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 8192 &&
                heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= 131072;
            bool mode_allows_confirmation = roundie_recovery_confirmation_allowed(startup_ota.running.state);
            roundie_ota_gui_health(mode_allows_confirmation && sensor_task != NULL && flash_bytes == ROUNDIE_BOARD_FLASH_BYTES &&
                psram_bytes == ROUNDIE_BOARD_PSRAM_BYTES && memory_ok && !state.display_fault &&
                state.transfer_errors == 0 && state.completed_transfers > 0);
            health_sent = true;
        }
        if (!recovery_screen && esp_timer_get_time() >= next_ui_update_us) {
            update_sensor_labels(&state);
            next_ui_update_us = esp_timer_get_time() + 1000000;
        }
        /* E5b.2: LVGL changes made after lv_timer_handler() (the labels
         * above) resume the refresh timer, which sets the time until the
         * next timer to 0; reading it again renders them in the next pass
         * instead of at the next unrelated wake. */
        uint32_t resumed_ms = lv_timer_get_time_until_next();
        if (resumed_ms < next_timer_ms) {
            next_timer_ms = resumed_ms;
        }
        atomic_store(&gui_lcd_errors, state.transfer_errors);
        error = esp_task_wdt_reset();
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "GUI watchdog feed: %s", esp_err_to_name(error));
            roundie_boot_diag_restart_site(ROUNDIE_RESTART_SITE_GUI_WATCHDOG, esp_timer_get_time());
            esp_restart();
            abort();
        }
        roundie_watchdog_gap_fed(ROUNDIE_WATCHDOG_GAP_GUI);
#if DISPLAY_SCALED
        /* Chunks still on the bus at the end of a refresh finish later. */
        collect_chunks(&state);
#endif
        portENTER_CRITICAL(&state.dma_lock);
        uint32_t dma_completions = state.dma_completions;
        portEXIT_CRITICAL(&state.dma_lock);
#if CONFIG_ROUNDIE_APP_RUNTIME
        roundie_launcher_exp_t launcher_exp = roundie_launcher_exp_counters();
        exp_counters.presents = launcher_exp.presents;
        exp_counters.render_overlaps = launcher_exp.render_overlaps;
#if CONFIG_ROUNDIE_EXP_COHERENCE
        static uint32_t views;
        if (launcher_exp.views != views) { /* a view ended: a new run */
            views = launcher_exp.views;
            exp_lower_kept = false;
        }
#endif
#endif
        roundie_gui_exp_update(&exp_counters);
        roundie_gui_record(iteration_at, pump_us, handler_us, wake_us, ui_before.pending,
            app_ui.pending, applied, &state.work, state.transfer_errors, dma_completions);
        /* E5b.1: the earliest deadline; INT64_MAX waits for a wake only. */
        int64_t now_us = esp_timer_get_time();
        int64_t deadline_us = INT64_MAX;
        if (next_timer_ms != LV_NO_TIMER_READY) {
            deadline_us = now_us + (int64_t)next_timer_ms * 1000;
        }
        if (touch_timer == NULL || storage_mode) {
            deadline_us = earliest(deadline_us, now_us + (int64_t)GUI_POLL_MS * 1000);
        }
        if (!recovery_screen && roundie_gui_bench_due()) {
            /* A benchmark invalidates the screen every pass: back to back
             * frames, one tick apart (below). */
            deadline_us = now_us;
        }
#if CONFIG_ROUNDIE_POWER
        deadline_us = earliest(deadline_us, roundie_power_gui_deadline());
#endif
#if CONFIG_ROUNDIE_APP_RUNTIME
        if (!recovery_screen) {
            deadline_us = earliest(deadline_us, roundie_watchface_gui_deadline(now_us));
            deadline_us = earliest(deadline_us, roundie_launcher_gui_deadline());
        }
#endif
        if (!health_sent) {
            deadline_us = earliest(deadline_us, self_test_at_us);
        }
        if (!recovery_screen && lv_obj_get_screen(state.ota_label) == lv_screen_active()) {
            deadline_us = earliest(deadline_us, next_ui_update_us);
        }
        const int64_t tick_us = (int64_t)portTICK_PERIOD_MS * 1000;
        if (deadline_us - now_us < tick_us || xSemaphoreTake(gui_wake_semaphore, 0) == pdTRUE) {
            /* Due or work arrived during this pass: sleep one tick, as before
             * E5b, so the GUI never runs back to back and idle tasks keep
             * their watchdog. A wake given meanwhile stays pending. */
            expected_wake_us = now_us + tick_us;
            vTaskDelay(1);
        } else if (deadline_us == INT64_MAX || deadline_us - now_us > (int64_t)GUI_WATCHDOG_WAIT_MS * 1000) {
            TickType_t delay_ticks = portMAX_DELAY;
            expected_wake_us = 0;
            if (deadline_us != INT64_MAX) {
                int64_t ticks = (deadline_us - now_us) / tick_us;
                if (ticks < (int64_t)portMAX_DELAY) {
                    delay_ticks = (TickType_t)ticks;
                    expected_wake_us = now_us + ticks * tick_us;
                }
            }
            gui_watchdog(false);
            (void)xSemaphoreTake(gui_wake_semaphore, delay_ticks);
            gui_watchdog(true);
        } else {
            TickType_t delay_ticks = (TickType_t)((deadline_us - now_us) / tick_us);
            expected_wake_us = now_us + (int64_t)delay_ticks * tick_us;
            (void)xSemaphoreTake(gui_wake_semaphore, delay_ticks);
        }
    }
}
