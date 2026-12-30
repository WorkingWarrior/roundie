/* The ESP-IDF surface of roundie_network/idf/service.c, for the host test. */
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_INVALID_CRC 0x109
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_WIFI_NOT_INIT 0x3001
#define ESP_ERR_WIFI_NOT_STOPPED 0x3003
const char *esp_err_to_name(esp_err_t error);
int64_t esp_timer_get_time(void);
#define EXT_RAM_BSS_ATTR

void stub_log(char level, const char *tag, const char *format, ...);
#define ESP_LOGE(tag, ...) stub_log('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) stub_log('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) stub_log('I', tag, __VA_ARGS__)
#define ESP_LOG_ERROR 1
#define esp_log_level_set(tag, level) ((void)0)

typedef uint32_t TickType_t;
typedef struct stub_task *TaskHandle_t;
typedef struct {
    pthread_mutex_t mutex;
} StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
#define portMAX_DELAY UINT32_MAX
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)((ms) / 10u))
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *storage);
int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks);
int xSemaphoreGive(SemaphoreHandle_t semaphore);
int xTaskCreate(void (*function)(void *), const char *name, uint32_t stack, void *argument, unsigned priority,
                TaskHandle_t *handle);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
void xTaskNotifyGive(TaskHandle_t task);
uint32_t ulTaskNotifyTake(int clear, TickType_t ticks);
void vTaskDelete(TaskHandle_t task);
#define uxTaskGetStackHighWaterMark(task) 0u

typedef const char *esp_event_base_t;
typedef void (*esp_event_handler_t)(void *, esp_event_base_t, int32_t, void *);
extern esp_event_base_t WIFI_EVENT, IP_EVENT;
#define ESP_EVENT_ANY_ID (-1)
#define IP_EVENT_STA_GOT_IP 0
#define WIFI_EVENT_STA_DISCONNECTED 5
#define WIFI_REASON_ASSOC_LEAVE 8
typedef struct {
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t reason;
} wifi_event_sta_disconnected_t;
esp_err_t esp_event_loop_create_default(void);
esp_err_t esp_event_handler_register(esp_event_base_t base, int32_t id, esp_event_handler_t handler, void *argument);
typedef struct esp_netif_obj esp_netif_t;
esp_err_t esp_netif_init(void);
esp_netif_t *esp_netif_create_default_wifi_sta(void);

typedef struct {
    int nvs_enable;
} wifi_init_config_t;
#define WIFI_INIT_CONFIG_DEFAULT() {0}
typedef union {
    struct {
        uint8_t ssid[32];
        uint8_t password[64];
        struct {
            int authmode;
        } threshold;
        int sae_pwe_h2e;
    } sta;
} wifi_config_t;
typedef struct {
    uint8_t ssid[33];
    int8_t rssi;
} wifi_ap_record_t;
#define WIFI_AUTH_WPA2_PSK 3
#define WIFI_AUTH_OPEN 0
#define WPA3_SAE_PWE_BOTH 2
#define WIFI_STORAGE_RAM 1
#define WIFI_MODE_STA 1
#define WIFI_IF_STA 0
#define WIFI_PS_MIN_MODEM 1
esp_err_t esp_wifi_init(const wifi_init_config_t *config);
esp_err_t esp_wifi_deinit(void);
esp_err_t esp_wifi_start(void);
esp_err_t esp_wifi_stop(void);
esp_err_t esp_wifi_connect(void);
esp_err_t esp_wifi_disconnect(void);
esp_err_t esp_wifi_set_config(int interface, wifi_config_t *config);
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *record);
#define esp_wifi_set_storage(storage) ESP_OK
#define esp_wifi_set_mode(mode) ESP_OK
#define esp_wifi_set_ps(mode) ESP_OK

typedef int nvs_handle_t;
#define NVS_READONLY 0
#define NVS_READWRITE 1
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle);
esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value);
esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *value, size_t *size);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t size);
esp_err_t nvs_commit(nvs_handle_t handle);
void nvs_close(nvs_handle_t handle);
