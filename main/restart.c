#include "restart.h"

#include <stdlib.h>
#include "esp_flash.h"
#include "esp_flash_chips/esp_flash_types.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "io_worker.h"
#include "sdkconfig.h"

static const char TAG[] = "restart";
static void (*flush_settings)(void);
static TaskHandle_t flush_task;

#if CONFIG_SPIRAM_XIP_FROM_PSRAM
/* With XIP from PSRAM a flash operation leaves the other tasks and core
 * running, so esp_restart() could reset the chip inside an erase of another
 * task; the flash stays busy across the reset. Takes the driver's lock, which
 * is held for each whole erase or program including its wait for the chip, and
 * never releases it: no new operation starts before the reset. The driver's
 * own operation timeouts bound the wait. Without XIP a flash operation stalls
 * the other core itself. */
static void hold_flash(void)
{
    esp_flash_t *chip = esp_flash_default_chip;
    if (chip != NULL && chip->os_func != NULL && chip->os_func->start != NULL) {
        (void)chip->os_func->start(chip->os_func_data, 0);
    }
}
#endif

void roundie_restart_init(void)
{
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
    esp_err_t error = esp_register_shutdown_handler(hold_flash);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Flash wait not registered: %s", esp_err_to_name(error));
    }
#endif
}

void roundie_restart_set_flush(void (*flush)(void))
{
    flush_task = xTaskGetCurrentTaskHandle();
    flush_settings = flush;
}

void roundie_restart_planned(void)
{
    /* Settings belong to their writer task; other tasks restart from states
     * that change none (USB storage mode, boot). */
    if (flush_settings != NULL && xTaskGetCurrentTaskHandle() == flush_task) {
        flush_settings();
    }
#if CONFIG_ROUNDIE_APP_RUNTIME
    /* A chunk boundary; LittleFS keeps a torn write safe if the wait ends. */
    (void)roundie_io_worker_park(ROUNDIE_IO_PARK_TIMEOUT_US);
#endif
    esp_restart();
    abort();
}
