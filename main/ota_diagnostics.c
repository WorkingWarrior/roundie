#include "ota_diagnostics.h"
#include "restart.h"

#include <stdio.h>
#include <string.h>
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#if CONFIG_ROUNDIE_NETWORK
#include "esp_timer.h"
#endif
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "roundie_ota_protocol.h"
#include "recovery_diagnostics.h"
#include "app_runtime.h"
#include "io_worker.h"
#include "roundie_storage_io.h"
#if CONFIG_ROUNDIE_NETWORK
#include "roundie_network.h"
#endif

static const char *TAG = "ota";
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static roundie_ota_status_t snapshot;
static bool health_received;
static bool health_passed;
static int64_t verification_started_us;
static void (*phase_wake)(void); /* under lock */

static void publish(void)
{
    roundie_ota_status_t status;
    roundie_ota_status(&status);
    portENTER_CRITICAL(&lock);
    void (*wake)(void) = status.phase != snapshot.phase ? phase_wake : NULL;
    snapshot = status;
    portEXIT_CRITICAL(&lock);
    if (wake != NULL) {
        wake();
    }
}

void roundie_ota_set_gui_wake(void (*wake)(void))
{
    portENTER_CRITICAL(&lock);
    phase_wake = wake;
    portEXIT_CRITICAL(&lock);
}

static void log_status(void)
{
    roundie_ota_status_t status;
    roundie_ota_status(&status);
    ESP_LOGI(TAG, "slot=%s version=%s state=%s other=%s/%s image=%u rollback=%u self_test=%u/%u result=%s",
             status.running.label, status.running.version,
             roundie_ota_image_state_name(status.running.state), status.other.label,
             roundie_ota_image_state_name(status.other.state), status.other.image_valid,
             status.rollback_possible, status.boot_checked, status.boot_passed,
             esp_err_to_name(status.last_error));
    if (status.other.state == ESP_OTA_IMG_INVALID || status.other.state == ESP_OTA_IMG_ABORTED) {
        ESP_LOGW(TAG, "Previous slot is INVALID/ABORTED; exact reset cause is not persisted by OTA manager");
    }
}

void roundie_ota_diagnostics_init(void)
{
    esp_err_t error = roundie_ota_init();
    ESP_LOGI(TAG, "OTAManager initialization: %s", esp_err_to_name(error));
    publish();
    log_status();
}

void roundie_ota_startup_failed(void)
{
#if CONFIG_ROUNDIE_OTA_TEST_UNCONFIRMED_RESET
    esp_err_t error = roundie_ota_test_hold_unconfirmed(ESP_FAIL);
#else
    esp_err_t error = roundie_ota_boot_result(false);
#endif
    ESP_LOGE(TAG, "Critical startup failure: %s; no automatic confirmation or reboot retry",
             esp_err_to_name(error));
    publish();
}

void roundie_ota_gui_health(bool passed)
{
    portENTER_CRITICAL(&lock);
    if (!health_received) {
        health_passed = passed;
        health_received = true;
    }
    portEXIT_CRITICAL(&lock);
}

void roundie_ota_snapshot(roundie_ota_status_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = snapshot;
    portEXIT_CRITICAL(&lock);
}

#if CONFIG_ROUNDIE_NETWORK
/* A refused BEGIN keeps the radio off this long, for the host to send it again. */
#define UPDATE_HOLD_US 10000000
static int64_t update_hold_until_us;

/* No radio while an image is received, verified or waits for activation
 * (ARCH-04). system_worker only, as every OTA command. */
static void update_network_block(int64_t now_us)
{
    roundie_ota_status_t status;
    roundie_ota_status(&status);
    bool updating = status.phase != ROUNDIE_OTA_IDLE &&
        /* A failed activation ends the update. */
        !(status.phase == ROUNDIE_OTA_ACTIVATION_PENDING && status.last_error != ESP_OK);
    roundie_network_block(ROUNDIE_NETWORK_BLOCK_UPDATE, updating || now_us < update_hold_until_us);
}
#endif

#if CONFIG_ROUNDIE_APP_RUNTIME
/* Before BEGIN: true once the radio's driver is removed. */
static bool update_network_off(void)
{
#if CONFIG_ROUNDIE_NETWORK
    update_hold_until_us = esp_timer_get_time() + UPDATE_HOLD_US;
    roundie_network_block(ROUNDIE_NETWORK_BLOCK_UPDATE, true);
    return roundie_network_off();
#else
    return true;
#endif
}
#endif

void roundie_ota_poll(int64_t now_us)
{
    roundie_ota_tick(now_us);
#if CONFIG_ROUNDIE_NETWORK
    update_network_block(now_us);
#endif
    roundie_ota_status_t status;
    roundie_ota_status(&status);
    if (status.initialized && !status.boot_checked) {
        if (verification_started_us == 0) {
            verification_started_us = now_us;
        }
        bool received;
        bool passed;
        portENTER_CRITICAL(&lock);
        received = health_received;
        passed = health_passed;
        portEXIT_CRITICAL(&lock);
        if (received || now_us - verification_started_us >= 5000000) {
#if CONFIG_ROUNDIE_OTA_TEST_UNCONFIRMED_RESET
            /* Compile-time arm, not a runtime command or persistent flag.
             * Never reset without a validated fallback and PENDING_VERIFY. */
            if (received && passed && roundie_ota_test_reset_allowed()) {
                ESP_LOGI(TAG, "ARMED core self-test PASS: PENDING_VERIFY with compatible VALID fallback; confirmation suppressed");
                ESP_LOGW(TAG, "ARMED DEVELOPMENT TEST: reset before confirmation; expect ABORTED + fallback");
                usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
                vTaskDelay(pdMS_TO_TICKS(100));
                roundie_restart_planned();
            }
            /* Never fall through to boot_result(false): that ordinary policy
             * can explicitly INVALIDATE/reboot and would be a different test.
             * Hold even if a mocked/unexpected restart call returns. */
            esp_err_t reason = received && passed ? ESP_ERR_OTA_ROLLBACK_FAILED : ESP_FAIL;
            esp_err_t error = roundie_ota_test_hold_unconfirmed(reason);
            ESP_LOGE(TAG, "ARMED reset refused/returned: reason=%s hold=%s; no confirmation or explicit rollback",
                     esp_err_to_name(reason), esp_err_to_name(error));
#else
            esp_err_t error = roundie_ota_boot_result(received && passed);
            ESP_LOGI(TAG, "Core self-test result: %s", esp_err_to_name(error));
#endif
            log_status();
        }
    }
    publish();
}

bool roundie_ota_restart_allowed(void)
{
#if CONFIG_ROUNDIE_APP_RUNTIME
    if (roundie_app_runtime_busy()) {
        return false;
    }
#endif
    roundie_ota_status_t status;
    roundie_ota_status(&status);
    if (!status.initialized) {
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
        return false; /* A broken REP layout must not bypass verification. */
#else
        return true; /* Historical legacy diagnostics have no OTA manager. */
#endif
    }
    return status.boot_checked && status.boot_passed &&
        (status.phase == ROUNDIE_OTA_IDLE || status.phase == ROUNDIE_OTA_ACTIVATION_PENDING);
}

void roundie_ota_command(char *line, bool discard)
{
    roundie_ota_command_t command;
    esp_err_t error = roundie_ota_parse(line, discard, &command);
    bool restart = false;
    /* Why a request was refused before execution (docs/storage-io.md, P1 fix 3):
     * "none"; a precondition with code 259 ("app", "transfer", "package",
     * "safe-mode", "not-ready"); or "network" or "io" with ROUNDIE_IO_BUSY_CODE (transient). */
    const char *refusal = "none";
    if (error == ESP_OK) {
#if CONFIG_ROUNDIE_APP_RUNTIME
        const char *busy_reason = NULL;
        roundie_storage_claim_result_t claim = ROUNDIE_STORAGE_CLAIM_GRANTED;
        if (command.operation != ROUNDIE_OTA_STATUS) {
            busy_reason = roundie_app_runtime_busy_reason();
        }
        /* The radio is confirmed off before anything of the update starts. */
        bool radio_off = busy_reason != NULL || command.operation != ROUNDIE_OTA_BEGIN || update_network_off();
        if (busy_reason == NULL && radio_off && command.operation == ROUNDIE_OTA_BEGIN) {
            claim = roundie_storage_claim_ota_try(roundie_app_runtime_busy);
            if (claim == ROUNDIE_STORAGE_CLAIM_RUNTIME_BUSY) {
                /* Work started between the two checks. */
                busy_reason = roundie_app_runtime_busy_reason();
                if (busy_reason == NULL) {
                    busy_reason = "package";
                }
            }
        }
        if (busy_reason != NULL) {
            error = ESP_ERR_INVALID_STATE;
            refusal = busy_reason;
        } else if (!radio_off) {
            /* Never waited for here: the worker does not block on the radio. */
            error = ROUNDIE_IO_BUSY_CODE;
            refusal = "network";
        } else if (claim == ROUNDIE_STORAGE_CLAIM_IO_STEP) {
            /* io_worker is between check and claim of a package job: it ends
             * within one step, so the host may retry (docs/storage-io.md point 1). */
            error = ROUNDIE_IO_BUSY_CODE;
            refusal = "io";
        } else
#endif
        if (command.operation == ROUNDIE_OTA_RESTART) {
            restart = roundie_ota_restart_allowed() ||
                (roundie_recovery_active() && roundie_recovery_restart_allowed());
            error = restart ? ESP_OK : ESP_ERR_INVALID_STATE;
            if (!restart) {
                refusal = "not-ready";
            }
        } else if ((command.operation == ROUNDIE_OTA_BEGIN || command.operation == ROUNDIE_OTA_ACTIVATE) &&
                   !roundie_recovery_confirmation_allowed(ESP_OTA_IMG_PENDING_VERIFY)) {
            /* A new image started from this Safe Mode inherits the latch and
             * can never confirm, so it would end INVALID (0.3.59, M9.1).
             * Leave Safe Mode first (RS1 REBOOT). */
            error = ESP_ERR_INVALID_STATE;
            refusal = "safe-mode";
        } else {
            error = roundie_ota_execute(&command);
        }
    }
    if (error == ESP_OK && command.operation == ROUNDIE_OTA_END) {
        ESP_LOGI(TAG, "System worker minimum stack remaining: %u bytes",
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
    publish();
    roundie_ota_status_t status;
    roundie_ota_status(&status);
    /* Arbitrary image descriptor text must not break JSON framing. ELF hash is
     * the exact identity; version is a printable diagnostic representation. */
    for (size_t i = 0; status.running.version[i] != '\0'; i++) {
        char ch = status.running.version[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_' || ch == '+')) {
            status.running.version[i] = '_';
        }
    }
    char response[1024];
    int length = snprintf(response, sizeof(response),
        "\n!RO1 %s %d {\"phase\":\"%s\",\"session\":\"%08lx\",\"received\":%zu,\"total\":%zu,"
        "\"running\":\"%s\",\"address\":%lu,\"ota_state\":\"%s\","
        "\"other\":\"%s\",\"other_state\":\"%s\",\"other_image\":%u,"
        "\"other_elf\":\"%s\",\"boot\":\"%s\",\"version\":\"%s\",\"elf\":\"%s\","
        "\"digest\":\"%s\",\"rollback\":%u,\"checked\":%u,\"passed\":%u,\"last_error\":%d,"
        "\"refusal\":\"%s\"}\n",
        command.id, (int)error, roundie_ota_phase_name(status.phase),
        (unsigned long)status.session, status.received, status.total, status.running.label, (unsigned long)status.running.address,
        roundie_ota_image_state_name(status.running.state), status.other.label,
        roundie_ota_image_state_name(status.other.state), status.other.image_valid, status.other.elf,
        status.boot, status.running.version, status.running.elf, status.digest,
        status.rollback_possible, status.boot_checked, status.boot_passed, (int)status.last_error, refusal);
    int written = -1;
    if (length > 0 && (size_t)length < sizeof(response)) {
        written = usb_serial_jtag_write_bytes(response, (size_t)length, pdMS_TO_TICKS(100));
    }
    if (restart && written == length) {
        roundie_boot_planned_restart();
        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
        vTaskDelay(pdMS_TO_TICKS(100));
        roundie_restart_planned();
    }
}
