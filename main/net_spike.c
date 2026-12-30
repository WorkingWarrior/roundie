#include "net_spike.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_NET_SPIKE
#include <string.h>
#include <time.h>
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

/*
 * Repeats the radio policy of §12.14.5 forever: init, connect, one verified
 * HTTPS GET, 10 s linger, stop and de-initialise, 10 s off. Every step logs
 * the heap, so the lowest internal value and what the radio gives back are
 * read from the console. The SSID and password are never logged.
 */

#define SPIKE_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define SPIKE_DMA_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)
#define SPIKE_GOT_IP BIT0
#define SPIKE_FAILED BIT1
#define SPIKE_GET_DONE BIT2

static const char *TAG = "netspike";
static EventGroupHandle_t events;

/*
 * One line per boundary. "phase_min" is the low since the previous line, taken
 * with the IDF local-minimum monitor; "boot_min" is the historical low since
 * boot without that reset. Both add up per-region lows, which need not happen
 * at the same moment. While a window is open, any other reader of the minimum
 * (HEALTH) sees the window's value.
 */
static void report(const char *phase)
{
    static bool monitoring;
    const unsigned phase_min = monitoring ? (unsigned)heap_caps_get_minimum_free_size(SPIKE_CAPS) : 0;
    const unsigned dma_phase_min = monitoring ? (unsigned)heap_caps_get_minimum_free_size(SPIKE_DMA_CAPS) : 0;
    if (monitoring) {
        (void)heap_caps_monitor_local_minimum_free_size_stop();
    }
    ESP_LOGI(TAG,
             "phase=%s free=%u phase_min=%u boot_min=%u largest=%u dma_free=%u dma_phase_min=%u dma_largest=%u "
             "psram_free=%u",
             phase, (unsigned)heap_caps_get_free_size(SPIKE_CAPS), phase_min,
             (unsigned)heap_caps_get_minimum_free_size(SPIKE_CAPS),
             (unsigned)heap_caps_get_largest_free_block(SPIKE_CAPS),
             (unsigned)heap_caps_get_free_size(SPIKE_DMA_CAPS), dma_phase_min,
             (unsigned)heap_caps_get_largest_free_block(SPIKE_DMA_CAPS),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    monitoring = heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
}

static bool ok(const char *step, esp_err_t error)
{
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "%s: %s", step, esp_err_to_name(error));
    }
    return error == ESP_OK;
}

static void on_event(void *argument, esp_event_base_t base, int32_t id, void *data)
{
    (void)argument;
    (void)data;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(events, SPIKE_GOT_IP);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(events, SPIKE_FAILED);
    }
}

/* Stack in PSRAM, as the design proposes for the HTTP worker. */
static void get_task(void *argument)
{
    (void)argument;
    const esp_http_client_config_t config = {
        .url = CONFIG_ROUNDIE_NET_SPIKE_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client != NULL && ok("open", esp_http_client_open(client, 0))) {
        (void)esp_http_client_fetch_headers(client);
        char chunk[512];
        int total = 0;
        int got;
        while ((got = esp_http_client_read(client, chunk, sizeof(chunk))) > 0) {
            total += got;
        }
        ESP_LOGI(TAG, "get status=%d bytes=%d read=%d stack_free=%u", esp_http_client_get_status_code(client), total,
                 got, (unsigned)uxTaskGetStackHighWaterMark(NULL));
        report("connected_tls");
        (void)esp_http_client_close(client);
    }
    if (client != NULL) {
        (void)esp_http_client_cleanup(client);
    }
    xEventGroupSetBits(events, SPIKE_GET_DONE);
    vTaskDeleteWithCaps(NULL);
}

static void cycle(void)
{
    const bool configured = CONFIG_ROUNDIE_NET_SPIKE_SSID[0] != '\0';
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    report("off");
    if (!ok("init", esp_wifi_init(&init))) {
        return;
    }
    wifi_config_t station = {0};
    strlcpy((char *)station.sta.ssid, CONFIG_ROUNDIE_NET_SPIKE_SSID, sizeof(station.sta.ssid));
    strlcpy((char *)station.sta.password, CONFIG_ROUNDIE_NET_SPIKE_PASSWORD, sizeof(station.sta.password));
    xEventGroupClearBits(events, SPIKE_GOT_IP | SPIKE_FAILED | SPIKE_GET_DONE);
    if (ok("storage", esp_wifi_set_storage(WIFI_STORAGE_RAM)) && ok("mode", esp_wifi_set_mode(WIFI_MODE_STA)) &&
        ok("config", esp_wifi_set_config(WIFI_IF_STA, &station)) && ok("start", esp_wifi_start()) &&
        ok("power_save", esp_wifi_set_ps(WIFI_PS_MIN_MODEM))) {
        report("started");
        if (!configured) {
            if (ok("scan", esp_wifi_scan_start(NULL, true))) {
                report("scanned_no_credentials");
                (void)esp_wifi_clear_ap_list();
            }
        } else if (ok("connect", esp_wifi_connect())) {
            const EventBits_t bits = xEventGroupWaitBits(events, SPIKE_GOT_IP | SPIKE_FAILED, pdFALSE, pdFALSE,
                                                         pdMS_TO_TICKS(20000));
            if ((bits & SPIKE_GOT_IP) != 0) {
                report("online");
                ESP_LOGI(TAG, "clock=%lld", (long long)time(NULL));
                if (xTaskCreateWithCaps(get_task, "netspike_get", 8192, NULL, 2, NULL,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
                    (void)xEventGroupWaitBits(events, SPIKE_GET_DONE, pdFALSE, pdFALSE, portMAX_DELAY);
                }
                vTaskDelay(pdMS_TO_TICKS(10000));
                report("linger");
            } else {
                ESP_LOGE(TAG, "not connected");
            }
        }
    }
    (void)esp_wifi_stop();
    (void)esp_wifi_deinit();
    report("deinit");
}

static void spike_task(void *argument)
{
    (void)argument;
    vTaskDelay(pdMS_TO_TICKS(30000));
    report("before_netif");
    events = xEventGroupCreate();
    const esp_err_t loop = esp_event_loop_create_default();
    if (events == NULL || !ok("netif", esp_netif_init()) || (loop != ESP_ERR_INVALID_STATE && !ok("loop", loop)) ||
        esp_netif_create_default_wifi_sta() == NULL ||
        !ok("wifi_events", esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL)) ||
        !ok("ip_events", esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL))) {
        ESP_LOGE(TAG, "setup failed");
        vTaskDelete(NULL);
    }
    for (;;) {
        cycle();
        vTaskDelay(pdMS_TO_TICKS(10000));
        report("idle_off");
    }
}

void roundie_net_spike_start(void)
{
    /* The driver prints the SSID at info level. */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    if (xTaskCreate(spike_task, "netspike", 4096, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "task not started");
    }
}
#else
void roundie_net_spike_start(void)
{
}
#endif
