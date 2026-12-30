/* The real idf/service.c + policy.c + credentials.c on host threads with a
 * fake Wi-Fi driver. The driver's delays, failures and event timing are set
 * per scenario: they show what service.c does IF the driver does that, not
 * how often it does. Usage: service_harness <scenario> */
#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s) { pthread_mutex_init(&s->m, NULL); return s; }
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) { (void)t; pthread_mutex_lock(&s->m); return 1; }
int xSemaphoreGive(SemaphoreHandle_t s) { pthread_mutex_unlock(&s->m); return 1; }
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
static void lost(uint8_t reason) { wifi_event_sta_disconnected_t e = {reason}; d_linked = false; handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &e); }
esp_err_t esp_netif_init(void) { return ESP_OK; }
esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
void *esp_netif_create_default_wifi_sta(void)
{
    if (netifs++ > 0) { say("ABORT: esp_netif_create_default_wifi_sta() again: duplicate key, IDF asserts (wifi_default.c:436-437)"); exit(0); }
    return &netifs;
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
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *r) { r->rssi = -50; return d_linked ? ESP_OK : ESP_FAIL; }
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

static void show(const char *what)
{
    static const char *const S[] = {"DISABLED", "NO_CONFIG", "IDLE", "CONNECTING", "ONLINE", "FAILED"};
    roundie_network_status_t s; roundie_network_status(&s);
    say("%-34s service: %s radio=%d | driver: initialising=%d init=%d rf=%d linked=%d", what, S[s.state], s.radio, d_initialising, d_init, d_started, d_linked);
}
static void sleep_in_init(void)
{
    roundie_network_init(); init_ms = 300;
    roundie_network_acquire(); while (!d_initialising) usleep(100);
    int64_t t = esp_timer_get_time(); bool ok = roundie_network_suspend(2000);
    say("suspend() = %s after %lld ms", ok ? "true (radio off)" : "false", (long long)(esp_timer_get_time() - t) / 1000);
    show("esp_light_sleep_start() allowed:");
    for (int i = 0; i < 40 && !d_started; i++) sleep_ms(10);
    show("still before resume():");
    sleep_ms(500); show("0.5 s later:");
}
static void deinit_fails(void)
{
    roundie_network_init(); roundie_network_acquire(); sleep_ms(300); fail_deinit = 1; roundie_network_release(); sleep_ms(300);
    show("after one failed deinit:");
    say("suspend() = %d (1: radio off)", roundie_network_suspend(2000)); roundie_network_resume();
    for (int i = 0; i < 2; i++) { roundie_network_acquire(); sleep_ms(300); show("new request:"); roundie_network_release(); sleep_ms(50); }
}
static void slow_stop(void)
{
    roundie_network_init(); roundie_network_acquire(); sleep_ms(300); stop_ms = 4000;
    int64_t t = esp_timer_get_time(); bool ok = roundie_network_suspend(2000);
    say("suspend() = %s after %lld ms; power_manager.c:422-426 logs and sleeps", ok ? "true" : "false", (long long)(esp_timer_get_time() - t) / 1000);
    show("esp_light_sleep_start() called:");
}
static void hook_ip_then_lost(int n) { if (n == 0) { d_linked = true; got_ip(); lost(200); } }
static void both_events(void)
{
    connect_hook = hook_ip_then_lost; /* before the worker runs again */
    roundie_network_init(); roundie_network_acquire(); sleep_ms(1000); show("GOT_IP, then link lost:");
    sleep_ms(60000); show("60 s later:");
    roundie_network_acquire(); sleep_ms(1000); show("a second user:");
    roundie_network_release(); roundie_network_release(); sleep_ms(5000); roundie_network_acquire(); sleep_ms(15000); show("released, new user 5 s later:");
}
static void hook_late_ip(int n) { if (n == 1) got_ip(); }
static void late_ip(void)
{
    connect_hook = hook_late_ip; roundie_network_init(); roundie_network_acquire(); sleep_ms(16000);
    show("late GOT_IP of 'a' while joining 'b':"); sleep_ms(60000); show("60 s later:");
}
static void netif_retry(void)
{
    fail_register_at = 2; roundie_network_init(); show("handler registration failed at boot:"); roundie_network_acquire(); sleep_ms(500); show("not reached");
}
static void prepare_fails(void)
{
    fail_deinit = 1; roundie_network_init(); show("prepare(): deinit failed:");
    roundie_network_acquire(); sleep_ms(300); show("first request:"); roundie_network_release(); sleep_ms(100);
    roundie_network_acquire(); sleep_ms(300); show("second request:");
}
static void prepare_blocked(void)
{
    stored_networks = 0; roundie_network_init(); roundie_network_block(ROUNDIE_NETWORK_BLOCK_UPDATE, true);
    say("blocked for UPDATE; first network added:"); roundie_network_add("a", 1, "", 0);
}
static void hook_ap_leave(int n) { if (n == 0) lost(8); } /* our disconnect() before the first connect raised no event */
static void ap_leave(void)
{
    connect_hook = hook_ap_leave; roundie_network_init(); roundie_network_acquire(); sleep_ms(1000);
    show("AP refused 'a' with reason 8:"); sleep_ms(15000); show("16 s after the request:");
}
int main(int argc, char **argv)
{
    static const struct { const char *name; void (*run)(void); } all[] = {
        {"sleep_in_init", sleep_in_init}, {"deinit_fails", deinit_fails}, {"slow_stop", slow_stop}, {"both_events", both_events},
        {"late_ip", late_ip}, {"ap_leave", ap_leave}, {"netif_retry", netif_retry}, {"prepare_fails", prepare_fails}, {"prepare_blocked", prepare_blocked}};
    origin = real_us();
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) if (argc == 2 && strcmp(argv[1], all[i].name) == 0) { all[i].run(); fflush(stdout); _exit(0); }
    return 2;
}
