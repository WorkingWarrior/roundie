#include "roundie_network.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_event.h"
#if CONFIG_HEAP_TRACING_STANDALONE
#include "esp_heap_caps.h"
#include "esp_heap_trace.h"
#endif
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#define WORKER_STACK 4096
#define WORKER_PRIORITY 2

static const char *TAG = "network";

/* `lock` guards everything below; it is never held across a radio call. */
static StaticSemaphore_t lock_storage;
static SemaphoreHandle_t lock;
static EXT_RAM_BSS_ATTR roundie_network_store_t store; /* tasks only */
static roundie_network_policy_t policy;
static TaskHandle_t worker;
static bool worker_running;
static bool initialised;
static bool netif_ready;
static esp_netif_t *netif; /* never removed: ESP-IDF cannot create it twice */
static uint32_t users;
static int64_t hold_until_us;
static uint32_t request_serial;
static uint32_t generation;
static uint32_t blockers;
static atomic_bool enabled = true;
static atomic_uint events;
static atomic_bool leaving;

/* What the driver is doing. Anything but OFF is published before the first
 * driver call, and only a successful teardown returns to OFF: a sleep, restart
 * or update waits for OFF, never for a timeout. */
typedef enum { RADIO_OFF, RADIO_STARTING, RADIO_ON, RADIO_STOPPING, RADIO_FAULT } radio_state_t;
static atomic_int radio_state = RADIO_OFF;
static bool driver_live;  /* initialised, not yet removed; its one user only */
static bool retry_stop;   /* lock held: a new blocker asks to stop a FAULT */
static char attempt_ssid[ROUNDIE_NETWORK_SSID_MAX]; /* lock held */
static size_t attempt_length;

static void take(void)
{
    (void)xSemaphoreTake(lock, portMAX_DELAY);
}

static void give(void)
{
    (void)xSemaphoreGive(lock);
}

/* Lock held. */
static roundie_network_inputs_t inputs_now(void)
{
    return (roundie_network_inputs_t){
        .enabled = atomic_load(&enabled),
        .blocked = blockers != 0u,
        .wanted = users > 0u || esp_timer_get_time() < hold_until_us,
        .networks = store.count,
        .request = request_serial,
        .generation = generation,
    };
}

/* System event task. */
static void on_event(void *argument, esp_event_base_t base, int32_t id, void *data)
{
    (void)argument;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        atomic_store(&leaving, false);
        atomic_fetch_or(&events, ROUNDIE_NETWORK_EVENT_GOT_IP);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        /* Our own disconnect before the next network is not a failure. */
        const wifi_event_sta_disconnected_t *lost = data;
        const bool left = lost->reason == WIFI_REASON_ASSOC_LEAVE;
        if (atomic_exchange(&leaving, false) && left) {
            return;
        }
        take();
        /* A late event of the network tried before says nothing about this one. */
        const bool stale = lost->ssid_len != 0 && (lost->ssid_len != attempt_length ||
                           memcmp(lost->ssid, attempt_ssid, attempt_length) != 0);
        give();
        if (stale) {
            return;
        }
        atomic_fetch_or(&events, ROUNDIE_NETWORK_EVENT_DISCONNECTED);
    } else {
        return;
    }
    take();
    if (worker != NULL) {
        xTaskNotifyGive(worker);
    }
    give();
}

/* Worker task, or prepare() while no worker can exist. Every part is made
 * once, so a failed call can be repeated. */
static bool netif_setup(void)
{
    if (netif_ready) {
        return true;
    }
    esp_err_t error = esp_netif_init();
    if (error == ESP_OK) {
        error = esp_event_loop_create_default();
        if (error == ESP_ERR_INVALID_STATE) {
            error = ESP_OK;
        }
    }
    if (error == ESP_OK && netif == NULL) {
        netif = esp_netif_create_default_wifi_sta();
        if (netif == NULL) {
            error = ESP_ERR_NO_MEM;
        }
    }
    if (error == ESP_OK) {
        error = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    }
    if (error == ESP_OK) {
        error = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    }
    netif_ready = error == ESP_OK;
    if (!netif_ready) {
        ESP_LOGE(TAG, "interface: %s", esp_err_to_name(error));
    }
    return netif_ready;
}

static esp_err_t driver_init(void)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0; /* this service owns the credentials */
    const esp_err_t error = esp_wifi_init(&init);
    driver_live = error == ESP_OK;
    return error;
}

/* Removes the driver and publishes OFF, or FAULT if it stays. */
static void driver_remove(void)
{
    const esp_err_t error = driver_live ? esp_wifi_deinit() : ESP_OK;
    driver_live = error != ESP_OK;
    if (driver_live) {
        ESP_LOGE(TAG, "deinit: %s", esp_err_to_name(error));
    }
    atomic_store(&radio_state, driver_live ? RADIO_FAULT : RADIO_OFF);
}

/* A diagnostic build only (CONFIG_HEAP_TRACING_STANDALONE): lists what a radio
 * session allocated and did not free. The dump holds addresses, no data. */
static void trace_session(bool begin)
{
#if CONFIG_HEAP_TRACING_STANDALONE
    static EXT_RAM_BSS_ATTR heap_trace_record_t records[512];
    static bool ready;
    if (!ready) {
        ready = heap_trace_init_standalone(records, sizeof(records) / sizeof(records[0])) == ESP_OK;
    }
    if (ready && begin) {
        (void)heap_trace_start(HEAP_TRACE_LEAKS);
    } else if (ready) {
        (void)heap_trace_stop();
        heap_trace_dump_caps(MALLOC_CAP_INTERNAL);
    }
#else
    (void)begin;
#endif
}

/*
 * What a radio session leaves allocated for good (the interface and the event
 * loop, about 8 KB, and the driver's one-time locks) is created here, before a
 * session, so that it does not end up in the middle of the free internal
 * memory that the driver's buffers leave behind. The driver is initialised and
 * removed again without starting the radio. No worker may run.
 */
static void prepare(void)
{
    static bool done;
    trace_session(true);
    if (done || driver_live || !netif_setup()) {
        atomic_store(&radio_state, driver_live ? RADIO_FAULT : RADIO_OFF);
        trace_session(false);
        return;
    }
    const int64_t started_us = esp_timer_get_time();
    const esp_err_t error = driver_init();
    driver_remove();
    trace_session(false); /* what stays splits the largest free block */
    done = error == ESP_OK && !driver_live;
    if (done) {
        ESP_LOGI(TAG, "prepared in %u ms", (unsigned)((esp_timer_get_time() - started_us) / 1000));
    } else {
        ESP_LOGW(TAG, "not prepared: %s", esp_err_to_name(error));
    }
}

/* Worker task: connect to the stored network `index`. */
static esp_err_t connect_to(uint8_t index)
{
    wifi_config_t config = {0};
    take();
    if (index < store.count) {
        const roundie_network_entry_t *entry = &store.entries[index];
        memcpy(config.sta.ssid, entry->ssid, entry->ssid_length);
        memcpy(config.sta.password, entry->password, entry->password_length);
        config.sta.threshold.authmode = entry->password_length > 0 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
        memcpy(attempt_ssid, entry->ssid, entry->ssid_length);
        attempt_length = entry->ssid_length;
    }
    give();
    atomic_store(&leaving, true);
    (void)esp_wifi_disconnect(); /* a previous attempt may still be running */
    esp_err_t error = esp_wifi_set_config(WIFI_IF_STA, &config);
    memset(&config, 0, sizeof(config));
    /* Events of the previous network are stale now. */
    atomic_store(&events, 0u);
    return error == ESP_OK ? esp_wifi_connect() : error;
}

/* IP events name no access point: an address that arrives late, for the
 * network tried before, is not this attempt's. */
static bool attempt_linked(void)
{
    wifi_ap_record_t record;
    if (esp_wifi_sta_get_ap_info(&record) != ESP_OK) {
        return false;
    }
    take();
    const bool same = strnlen((const char *)record.ssid, sizeof(record.ssid)) == attempt_length &&
                      memcmp(record.ssid, attempt_ssid, attempt_length) == 0;
    give();
    return same;
}

static esp_err_t radio_start(uint8_t index)
{
    trace_session(true);
    if (!netif_setup()) {
        return ESP_FAIL;
    }
    if (driver_live) { /* left by a failed teardown */
        /* Not driver_remove(): a blocker must not read OFF in between. */
        (void)esp_wifi_stop();
        if (esp_wifi_deinit() != ESP_OK) {
            return ESP_ERR_INVALID_STATE;
        }
        driver_live = false;
    }
    esp_err_t error = driver_init();
    if (error != ESP_OK) {
        return error;
    }
    error = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (error == ESP_OK) {
        error = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (error == ESP_OK) {
        error = esp_wifi_start();
    }
    if (error == ESP_OK) {
        error = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    }
    if (error == ESP_OK) {
        atomic_store(&radio_state, RADIO_ON);
        error = connect_to(index);
    }
    return error;
}

static void radio_stop(void)
{
    atomic_store(&radio_state, RADIO_STOPPING);
    if (driver_live) {
        (void)esp_wifi_disconnect();
        (void)esp_wifi_stop();
    }
    driver_remove();
    trace_session(false);
    atomic_store(&events, 0u);
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Exists only while the radio is on or wanted. */
static void worker_task(void *argument)
{
    (void)argument;
    take();
    worker = xTaskGetCurrentTaskHandle();
    for (;;) {
        uint32_t pending = atomic_exchange(&events, 0u);
        if ((pending & ROUNDIE_NETWORK_EVENT_GOT_IP) != 0u) {
            give();
            if (!attempt_linked()) {
                pending &= ~ROUNDIE_NETWORK_EVENT_GOT_IP;
            }
            take();
        }
        const roundie_network_inputs_t inputs = inputs_now();
        const roundie_network_action_t action = roundie_network_policy_step(&policy, now_ms(), &inputs, pending);
        const uint8_t index = policy.index;
        if (action == ROUNDIE_NETWORK_DO_NOTHING) {
            if (retry_stop && !policy.radio) {
                retry_stop = false;
                atomic_store(&radio_state, RADIO_STOPPING);
                give();
                radio_stop();
                take();
                continue;
            }
            if (!policy.radio) {
                break; /* nothing left to do: give the stack back */
            }
            uint32_t wait = roundie_network_policy_wait_ms(&policy, now_ms());
            const int64_t held_us = hold_until_us - esp_timer_get_time();
            if (held_us > 0 && (uint64_t)held_us / 1000u + 1u < wait) {
                wait = (uint32_t)(held_us / 1000) + 1u;
            }
            give();
            (void)ulTaskNotifyTake(pdTRUE, wait == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(wait) + 1u);
            take();
            continue;
        }
        /* Under the lock that read the blockers: who blocks after this sees it. */
        if (action == ROUNDIE_NETWORK_DO_START) {
            atomic_store(&radio_state, RADIO_STARTING);
        }
        give();
        esp_err_t error = ESP_OK;
        if (action == ROUNDIE_NETWORK_DO_START) {
            error = radio_start(index);
        } else if (action == ROUNDIE_NETWORK_DO_CONNECT) {
            error = connect_to(index);
        } else {
            radio_stop();
            ESP_LOGI(TAG, "radio off, worker stack free %u", (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "radio: %s", esp_err_to_name(error));
            atomic_fetch_or(&events, ROUNDIE_NETWORK_EVENT_RADIO_ERROR);
        }
        take();
    }
    worker = NULL;
    worker_running = false;
    give();
    vTaskDelete(NULL);
}

/* Lock held: the worker sees the new inputs. */
static void kick(void)
{
    if (worker != NULL) {
        xTaskNotifyGive(worker);
        return;
    }
    const roundie_network_inputs_t inputs = inputs_now();
    if (worker_running || (!retry_stop && (!inputs.wanted || !inputs.enabled || inputs.blocked ||
                                           inputs.networks == 0u))) {
        return;
    }
    worker_running = xTaskCreate(worker_task, "network", WORKER_STACK, NULL, WORKER_PRIORITY, NULL) == pdPASS;
    if (!worker_running) {
        ESP_LOGE(TAG, "worker not started");
    }
}

static void load(void)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open("network", NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return; /* nothing stored yet */
    }
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "settings unreadable (%s): off", esp_err_to_name(error));
        atomic_store(&enabled, false);
        return;
    }
    uint8_t stored = 1;
    error = nvs_get_u8(handle, "on", &stored);
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "switch unreadable (%s): off", esp_err_to_name(error));
        stored = 0;
    }
    atomic_store(&enabled, stored != 0);
    uint8_t blob[ROUNDIE_NETWORK_BLOB_SIZE];
    size_t size = sizeof(blob);
    error = nvs_get_blob(handle, "store", blob, &size);
    if (error == ESP_OK && !roundie_network_store_decode(&store, blob, size)) {
        error = ESP_ERR_INVALID_CRC;
    }
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "stored networks ignored: %s", esp_err_to_name(error)); /* kept in flash */
    }
    memset(blob, 0, sizeof(blob));
    nvs_close(handle);
}

esp_err_t roundie_network_init(void)
{
    if (initialised) {
        return ESP_ERR_INVALID_STATE;
    }
    lock = xSemaphoreCreateMutexStatic(&lock_storage);
    /* The driver prints the SSID. */
    esp_log_level_set("wifi", ESP_LOG_ERROR);
    load();
    if (atomic_load(&enabled) && store.count > 0) {
        atomic_store(&radio_state, RADIO_STARTING);
        prepare();
    }
    initialised = true;
    return ESP_OK;
}

bool roundie_network_enabled(void)
{
    return atomic_load(&enabled);
}

void roundie_network_set_enabled(bool on)
{
    if (!initialised) {
        return;
    }
    atomic_store(&enabled, on);
    take();
    kick();
    give();
}

bool roundie_network_store_switch(void)
{
    if (!initialised) {
        return false; /* the value in RAM is not the stored one */
    }
    nvs_handle_t handle;
    esp_err_t error = nvs_open("network", NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_u8(handle, "on", atomic_load(&enabled) ? 1 : 0);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "switch not stored: %s", esp_err_to_name(error));
    }
    return error == ESP_OK;
}

void roundie_network_acquire(void)
{
    if (!initialised) {
        return;
    }
    take();
    users++;
    request_serial++;
    kick();
    give();
}

void roundie_network_release(void)
{
    if (!initialised) {
        return;
    }
    take();
    if (users > 0u) {
        users--;
    }
    kick();
    give();
}

void roundie_network_hold(uint32_t milliseconds)
{
    if (!initialised) {
        return;
    }
    take();
    hold_until_us = esp_timer_get_time() + (int64_t)milliseconds * 1000;
    request_serial++;
    kick();
    give();
}

void roundie_network_block(uint32_t reason, bool blocked)
{
    if (!initialised) {
        return;
    }
    take();
    const uint32_t before = blockers;
    blockers = blocked ? blockers | reason : blockers & ~reason;
    /* Every block of a faulty radio tries its teardown again, also one that
     * is already set. */
    const bool retry = blocked && atomic_load(&radio_state) == RADIO_FAULT;
    if (retry) {
        retry_stop = true;
    }
    if (retry || blockers != before) {
        kick();
    }
    give();
}

bool roundie_network_off(void)
{
    return atomic_load(&radio_state) == RADIO_OFF;
}

void roundie_network_status(roundie_network_status_t *status)
{
    *status = (roundie_network_status_t){.state = ROUNDIE_NETWORK_DISABLED};
    if (!initialised) {
        return;
    }
    take();
    const roundie_network_inputs_t inputs = inputs_now();
    *status = (roundie_network_status_t){
        .state = roundie_network_policy_state(&policy, &inputs),
        .stored = store.count,
        .enabled = inputs.enabled,
        .radio = atomic_load(&radio_state) != RADIO_OFF,
    };
    give();
    wifi_ap_record_t record;
    if (status->state == ROUNDIE_NETWORK_ONLINE && esp_wifi_sta_get_ap_info(&record) == ESP_OK) {
        status->rssi = record.rssi;
    }
}

static esp_err_t write_store(const roundie_network_store_t *next)
{
    uint8_t *blob = malloc(ROUNDIE_NETWORK_BLOB_SIZE); /* off the caller's stack */
    if (blob == NULL) {
        return ESP_ERR_NO_MEM;
    }
    roundie_network_store_encode(next, blob);
    nvs_handle_t handle;
    esp_err_t error = nvs_open("network", NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_blob(handle, "store", blob, ROUNDIE_NETWORK_BLOB_SIZE);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    memset(blob, 0, ROUNDIE_NETWORK_BLOB_SIZE);
    free(blob);
    return error;
}

/* The list has one writer (the console's task), so the flash write needs no
 * lock: the GUI's switch never waits for flash. */
static esp_err_t change(const char *ssid, size_t ssid_length, const char *password, size_t password_length,
                        bool add)
{
    if (!initialised) {
        return ESP_ERR_INVALID_STATE;
    }
    roundie_network_store_t *next = malloc(sizeof(*next));
    if (next == NULL) {
        return ESP_ERR_NO_MEM;
    }
    take();
    *next = store;
    give();
    const roundie_network_store_result_t result =
        add ? roundie_network_store_add(next, ssid, ssid_length, password, password_length)
            : roundie_network_store_remove(next, ssid, ssid_length);
    const esp_err_t error = result == ROUNDIE_NETWORK_STORE_OK          ? write_store(next)
                            : result == ROUNDIE_NETWORK_STORE_FULL      ? ESP_ERR_NO_MEM
                            : result == ROUNDIE_NETWORK_STORE_NOT_FOUND ? ESP_ERR_NOT_FOUND
                                                                        : ESP_ERR_INVALID_ARG;
    if (error == ESP_OK) {
        take();
        store = *next;
        generation++;
        /* The first network since boot: prepare before a worker can exist;
         * claiming the worker keeps the switch from starting one meanwhile. */
        if (atomic_load(&enabled) && store.count > 0 && !worker_running && blockers == 0u &&
            !driver_live) {
            worker_running = true;
            atomic_store(&radio_state, RADIO_STARTING);
            give();
            prepare();
            take();
            worker_running = false;
        }
        kick();
        give();
    }
    memset(next, 0, sizeof(*next));
    free(next);
    return error;
}

esp_err_t roundie_network_add(const char *ssid, size_t ssid_length, const char *password, size_t password_length)
{
    return change(ssid, ssid_length, password, password_length, true);
}

esp_err_t roundie_network_remove(const char *ssid, size_t ssid_length)
{
    return change(ssid, ssid_length, NULL, 0, false);
}

bool roundie_network_ssid(uint8_t index, char ssid[ROUNDIE_NETWORK_SSID_MAX], size_t *length)
{
    if (!initialised) {
        return false;
    }
    take();
    const bool found = index < store.count;
    if (found) {
        memcpy(ssid, store.entries[index].ssid, store.entries[index].ssid_length);
        *length = store.entries[index].ssid_length;
    }
    give();
    return found;
}
