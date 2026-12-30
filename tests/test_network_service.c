/* The real idf/service.c, policy.c and credentials.c on host threads with a
 * fake Wi-Fi driver whose delays, failures and event timing each scenario
 * sets (from docs/architecture/evidence/repro). Usage: <scenario> */
#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <unistd.h>
#include "roundie_network.h"
#include "stub.h"
#define SCALE 20

static int64_t real_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000LL + t.tv_nsec / 1000; }
static int64_t origin;
int64_t esp_timer_get_time(void) { return (real_us() - origin) * SCALE; }
static void sleep_ms(uint32_t sim) { usleep(sim * 1000u / SCALE); }
static void say(const char *f, ...)
{
    va_list a; va_start(a, f); printf("  %6lld ms  ", (long long)(esp_timer_get_time() / 1000)); vprintf(f, a); puts(""); fflush(stdout); va_end(a);
}
void stub_log(char l, const char *t, const char *f, ...)
{
    va_list a; va_start(a, f); printf("  %6lld ms  log %c %s: ", (long long)(esp_timer_get_time() / 1000), l, t); vprintf(f, a); puts(""); fflush(stdout); va_end(a);
}
const char *esp_err_to_name(esp_err_t e)
{
    switch (e) { case 0: return "ESP_OK"; case 0x101: return "ESP_ERR_NO_MEM"; case 0x103: return "ESP_ERR_INVALID_STATE"; case 0x3003: return "ESP_ERR_WIFI_NOT_STOPPED"; default: return "error"; }
}
/* FreeRTOS */
struct stub_task { pthread_mutex_t m; pthread_cond_t c; uint32_t n; void (*f)(void *); void *a; };
static _Thread_local struct stub_task *self;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s) { pthread_mutex_init(&s->mutex, NULL); return s; }
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) { (void)t; pthread_mutex_lock(&s->mutex); return 1; }
int xSemaphoreGive(SemaphoreHandle_t s) { pthread_mutex_unlock(&s->mutex); return 1; }
static void *run(void *t) { self = t; self->f(self->a); return NULL; }
int xTaskCreate(void (*f)(void *), const char *n, uint32_t s, void *a, unsigned p, TaskHandle_t *h)
{
    (void)n; (void)s; (void)p; (void)h;
    struct stub_task *t = calloc(1, sizeof(*t)); pthread_mutex_init(&t->m, NULL); pthread_cond_init(&t->c, NULL); t->f = f; t->a = a;
    pthread_t id; pthread_create(&id, NULL, run, t); pthread_detach(id); return pdPASS;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return self; }
void xTaskNotifyGive(TaskHandle_t t) { pthread_mutex_lock(&t->m); t->n++; pthread_cond_signal(&t->c); pthread_mutex_unlock(&t->m); }
uint32_t ulTaskNotifyTake(int clear, TickType_t ticks)
{
    (void)clear; pthread_mutex_lock(&self->m);
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    int64_t ns = t.tv_nsec + (int64_t)ticks * 10000000LL / SCALE; t.tv_sec += ns / 1000000000LL; t.tv_nsec = ns % 1000000000LL;
    while (self->n == 0) { if (ticks == portMAX_DELAY) pthread_cond_wait(&self->c, &self->m); else if (pthread_cond_timedwait(&self->c, &self->m, &t) != 0) break; }
    uint32_t n = self->n; self->n = 0; pthread_mutex_unlock(&self->m); return n;
}
void vTaskDelay(TickType_t t) { sleep_ms(t * 10u); }
void vTaskDelete(TaskHandle_t t) { (void)t; pthread_exit(NULL); }
/* Fake driver: d_* is the truth, compared with what the service reports. */
static atomic_bool d_initialising, d_init, d_started, d_linked;
static atomic_int d_index; /* first byte of the SSID configured last */
static uint32_t init_ms = 60, stop_ms = 20;
static int fail_deinit, fail_register_at, registered, netifs;
static void (*connect_hook)(int n);
static int connects;
esp_event_base_t WIFI_EVENT = "WIFI", IP_EVENT = "IP";
static esp_event_handler_t handler;
static void got_ip(void) { handler(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, NULL); }
static void lost_from(char ssid, uint8_t reason) { wifi_event_sta_disconnected_t e = {.ssid = {(uint8_t)ssid}, .ssid_len = 1, .reason = reason}; d_linked = false; handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &e); }
static void lost(uint8_t reason) { lost_from((char)d_index, reason); }
esp_err_t esp_netif_init(void) { return ESP_OK; }
esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
esp_netif_t *esp_netif_create_default_wifi_sta(void)
{
    if (netifs++ > 0) { say("ABORT: esp_netif_create_default_wifi_sta() again: duplicate key, IDF asserts (wifi_default.c:436-437)"); exit(1); }
    return (esp_netif_t *)&netifs;
}
esp_err_t esp_event_handler_register(esp_event_base_t b, int32_t i, esp_event_handler_t h, void *a) { (void)b; (void)i; (void)a; if (++registered == fail_register_at) return ESP_ERR_NO_MEM; handler = h; return ESP_OK; }
esp_err_t esp_wifi_init(const wifi_init_config_t *c)
{
    (void)c; if (d_init) return ESP_ERR_INVALID_STATE; /* wifi_init.c:374-377 */
    d_initialising = true; say("driver: init begins"); sleep_ms(init_ms); d_init = true; d_initialising = false; say("driver: init done"); return ESP_OK;
}
esp_err_t esp_wifi_deinit(void)
{
    if (!d_init) return ESP_ERR_WIFI_NOT_INIT;
    if (fail_deinit > 0) { fail_deinit--; return ESP_ERR_WIFI_NOT_STOPPED; } /* wifi_init.c:208-211 */
    d_init = false; say("driver: deinit done"); return ESP_OK;
}
esp_err_t esp_wifi_start(void) { d_started = true; say("driver: RF started"); return ESP_OK; }
esp_err_t esp_wifi_stop(void) { sleep_ms(stop_ms); d_started = false; d_linked = false; say("driver: RF stopped"); return ESP_OK; }
esp_err_t esp_wifi_set_config(int i, wifi_config_t *c) { (void)i; d_index = c->sta.ssid[0]; return ESP_OK; }
esp_err_t esp_wifi_disconnect(void) { d_linked = false; return ESP_OK; }
esp_err_t esp_wifi_connect(void) { say("driver: connect to '%c'", d_index); if (connect_hook) connect_hook(connects); connects++; return ESP_OK; }
static atomic_int d_linked_to; /* 0: the configured network */
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *r) { memset(r, 0, sizeof(*r)); r->ssid[0] = (uint8_t)(d_linked_to ? d_linked_to : d_index); r->rssi = -50; return d_linked ? ESP_OK : ESP_FAIL; }
/* NVS with networks 'a' and 'b' */
esp_err_t nvs_open(const char *n, int m, nvs_handle_t *h) { (void)n; (void)m; *h = 1; return ESP_OK; }
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v) { (void)h; (void)k; *v = 1; return ESP_OK; }
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { (void)h; (void)k; (void)v; return ESP_OK; }
static int stored_networks = 2;
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *o, size_t *s)
{
    (void)h; (void)k; if (stored_networks == 0) return ESP_ERR_NVS_NOT_FOUND;
    static roundie_network_store_t st; roundie_network_store_add(&st, "a", 1, "", 0); if (stored_networks > 1) roundie_network_store_add(&st, "b", 1, "", 0);
    roundie_network_store_encode(&st, o); *s = ROUNDIE_NETWORK_BLOB_SIZE; return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *o, size_t s) { (void)h; (void)k; (void)o; (void)s; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }

static roundie_network_status_t status(void)
{
    roundie_network_status_t s;
    roundie_network_status(&s);
    return s;
}
/* Simulated milliseconds. */
static bool wait_off(int ms)
{
    for (int waited = 0; !roundie_network_off() && waited < ms; waited += 50) {
        sleep_ms(50);
    }
    return roundie_network_off();
}
/* A block during the driver's start: not off until it is removed (ARCH-02). */
static void sleep_in_init(void)
{
    roundie_network_init(); init_ms = 300;
    roundie_network_acquire(); while (!d_initialising) usleep(100);
    roundie_network_block(ROUNDIE_NETWORK_BLOCK_SLEEP, true);
    assert(!roundie_network_off());
    assert(wait_off(3000) && !d_init && !d_started);
    sleep_ms(500); assert(roundie_network_off() && !d_init && !d_started);
}
/* A teardown that fails is a fault, never off, and is retried (ARCH-03). */
static void deinit_fails(void)
{
    roundie_network_init(); roundie_network_acquire(); sleep_ms(300);
    fail_deinit = 1; roundie_network_release(); roundie_network_block(ROUNDIE_NETWORK_BLOCK_UPDATE, true);
    sleep_ms(500);
    if (d_init) { /* the block that found the fault asks for another stop */
        assert(!roundie_network_off());
        roundie_network_block(ROUNDIE_NETWORK_BLOCK_UPDATE, true); /* already set */
        assert(wait_off(3000));
    }
    assert(!d_init && roundie_network_off());
    roundie_network_block(ROUNDIE_NETWORK_BLOCK_UPDATE | ROUNDIE_NETWORK_BLOCK_SLEEP, false);
    roundie_network_acquire(); sleep_ms(300);
    assert(status().state == ROUNDIE_NETWORK_CONNECTING && d_started);
}
static void fault_next_request(void)
{
    fail_deinit = 1; roundie_network_init(); assert(!roundie_network_off() && d_init);
    roundie_network_acquire(); sleep_ms(500);
    assert(status().state == ROUNDIE_NETWORK_CONNECTING && d_started);
}
static void slow_stop(void)
{
    roundie_network_init(); roundie_network_acquire(); sleep_ms(300); stop_ms = 4000;
    roundie_network_block(ROUNDIE_NETWORK_BLOCK_SLEEP, true);
    assert(!wait_off(2000) && status().radio); /* a deadline is not "off" */
    assert(wait_off(4000));
}
static void hook_ip_then_lost(int n) { if (n == 0) { d_linked = true; got_ip(); lost(200); } }
static void both_events(void)
{
    connect_hook = hook_ip_then_lost; /* before the worker runs again */
    roundie_network_init(); roundie_network_acquire(); sleep_ms(1000);
    assert(status().state == ROUNDIE_NETWORK_CONNECTING && connects > 1); /* ARCH-05 */
}
/* The address of 'a' arrives while 'b' is being joined. */
static void hook_late_ip(int n) { if (n == 1) { d_linked = true; d_linked_to = 'a'; got_ip(); } }
static void late_ip(void)
{
    connect_hook = hook_late_ip; roundie_network_init(); roundie_network_acquire(); sleep_ms(16000);
    assert(connects == 2 && status().state == ROUNDIE_NETWORK_CONNECTING);
}
static void hook_late_lost(int n) { if (n == 1) lost_from('a', 200); }
static void late_disconnect(void)
{
    connect_hook = hook_late_lost; roundie_network_init(); roundie_network_acquire(); sleep_ms(16000);
    assert(connects == 2 && status().state == ROUNDIE_NETWORK_CONNECTING);
}
/* A failed registration at boot is repeated without creating twice (ARCH-08). */
static void netif_retry(void)
{
    fail_register_at = 2; roundie_network_init(); roundie_network_acquire(); sleep_ms(500);
    assert(d_started && netifs == 1);
}
static void prepare_blocked(void)
{
    stored_networks = 0; roundie_network_init(); roundie_network_block(ROUNDIE_NETWORK_BLOCK_UPDATE, true);
    assert(roundie_network_add("a", 1, "", 0) == ESP_OK);
    assert(netifs == 0 && roundie_network_off());
}
int main(int argc, char **argv)
{
    static const struct { const char *name; void (*run)(void); } all[] = {
        {"sleep_in_init", sleep_in_init}, {"deinit_fails", deinit_fails}, {"fault_next_request", fault_next_request},
        {"slow_stop", slow_stop}, {"both_events", both_events}, {"late_ip", late_ip},
        {"late_disconnect", late_disconnect}, {"netif_retry", netif_retry}, {"prepare_blocked", prepare_blocked}};
    origin = real_us();
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) if (argc == 2 && strcmp(argv[1], all[i].name) == 0) { all[i].run(); fflush(stdout); _exit(0); }
    return 2;
}
