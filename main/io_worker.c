#include "io_worker.h"
#include "sdkconfig.h"

#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "app_runtime.h"
#include "elf_diagnostics.h"
#include "face_diagnostics.h"
#include "package_diagnostics.h"
#include "roundie_boot_guard.h"
#include "roundie_bounded_io.h"
#include "roundie_launcher.h"
#include "roundie_watchface.h"
#include "roundie_elf.h"
#include "roundie_elf_draw.h"
#include "roundie_storage_io.h"
#include "storage_import.h"
#include "time_protocol.h"
#include "watchdog_gap.h"

static_assert(ROUNDIE_IO_LINE_CAPACITY == ROUNDIE_TIME_LINE_CAPACITY,
              "a forwarded line must fit the framer's line");

static const char *TAG = "io_worker";

/* RP1 needs 12 KiB (the stack system_worker had for it). Priority 1 is V1,
 * chosen from the P1 step 4 measurements (docs/storage-io.md). */
#define IO_WORKER_STACK 12288
#define IO_WORKER_PRIORITY 1
#define IO_QUEUE_LENGTH 2
/* E5b: io_worker sleeps until a wake (a forwarded line, a storage job, an
 * application log line, a lifecycle change, a launcher, face or import
 * request, a park). The heartbeat bounds the sleep for what has no wake:
 * its task watchdog (CONFIG_ESP_TASK_WDT_TIMEOUT_S), the 10 s expiry of an
 * interrupted transfer (packages, faces, RE1) and a change of the admission
 * policy. An active import is stepped every IO_IMPORT_STEP_MS.
 *
 * E5b.1: IO_HEARTBEAT_MS applies only while one of those deadlines can be
 * pending: a transfer (package, face or RE1 staging) or an application
 * lifecycle with stop timeouts. A change of the admission policy wakes this
 * worker from system_worker, where all its inputs change. Otherwise the
 * worker only keeps its watchdog, every IO_IDLE_HEARTBEAT_MS (half of the
 * 10 s CONFIG_ESP_TASK_WDT_TIMEOUT_S). */
#define IO_HEARTBEAT_MS 1000
#define IO_IDLE_HEARTBEAT_MS 5000
#define IO_IMPORT_STEP_MS 10

static TaskHandle_t task;
static QueueHandle_t queue;
static SemaphoreHandle_t resume_signal;
static atomic_bool park_requested;
static _Atomic uint32_t park_epoch; /* of the latest park request; never 0 */
static _Atomic uint32_t parked_epoch; /* the request io_worker is parked for, 0: not parked */

#if CONFIG_ROUNDIE_DEV_ELF
/* Development statistics for P1 step 4 (RS1 IOSTAT): the longest gap between
 * two watchdog feeds by io_worker and the park latency seen by callers. */
static _Atomic int64_t feed_last_us;
static _Atomic int64_t feed_gap_max_us;
static _Atomic uint32_t park_count;
static _Atomic uint32_t park_timeouts;
static _Atomic int64_t park_max_us;
static _Atomic int64_t park_requested_us; /* 0: this request is counted */
#endif

#if CONFIG_ROUNDIE_APP_RUNTIME
/* io_worker only: feed the task watchdog (and, in development builds, record
 * the gap since the previous feed). */
static void watchdog_feed(void)
{
    esp_task_wdt_reset();
#if CONFIG_ROUNDIE_DEV_ELF
    int64_t now = esp_timer_get_time();
    int64_t last = atomic_exchange(&feed_last_us, now);
    if (last != 0 && now - last > atomic_load(&feed_gap_max_us)) {
        atomic_store(&feed_gap_max_us, now - last);
    }
#endif
}
#endif

void roundie_io_worker_wake(void)
{
    if (task != NULL) {
        xTaskNotifyGive(task);
    }
}

static bool queue_try_send(const roundie_io_line_t *item)
{
    if (queue == NULL || xQueueSend(queue, item, 0) != pdTRUE) {
        return false;
    }
    roundie_io_worker_wake();
    return true;
}

static void serial_write(const char *bytes, size_t length)
{
    usb_serial_jtag_write_bytes(bytes, length, pdMS_TO_TICKS(100));
}

static roundie_io_forwarder_t forwarder = {
    .try_send = queue_try_send,
    .write = serial_write,
};

void roundie_io_worker_forward(const char *line, bool discard)
{
    if (!roundie_io_forward(&forwarder, line, discard)) {
        ESP_LOGW(TAG, "Queue full: answered BUSY (%" PRIu32 " so far)", forwarder.busy);
    }
}

#if CONFIG_ROUNDIE_APP_RUNTIME
/* io_worker only: blocks while a park is requested. Called between jobs and,
 * through the bounded I/O hook, between two VFS calls of one transfer. */
static void park_point(void)
{
    if (xTaskGetCurrentTaskHandle() != task || !atomic_load(&park_requested)) {
        return;
    }
    while (atomic_load(&park_requested)) {
        /* Again for each request: one made before this loop ended is a new one. */
        atomic_store(&parked_epoch, atomic_load(&park_epoch));
        xSemaphoreTake(resume_signal, pdMS_TO_TICKS(1000));
        watchdog_feed();
    }
    atomic_store(&parked_epoch, 0);
}

#if CONFIG_ROUNDIE_DEV_ELF
/* Development builds: a bounded VFS call outside io_worker (after startup) or
 * under the claim mutex is a design error, not a runtime condition. */
static void storage_guard(void)
{
    roundie_storage_access_t access = roundie_storage_access_check();
    if (access != ROUNDIE_STORAGE_ACCESS_OK) {
        ESP_LOGE(TAG, "VFS call %s", access == ROUNDIE_STORAGE_ACCESS_UNDER_CLAIM ? "under the claim mutex" : "outside the owner");
        abort();
    }
}
#endif

#if CONFIG_ROUNDIE_DEV_ELF
static _Atomic int64_t stall_until_us;

/* Development hook (RS1 IOSTALL): io_worker serves nothing until the deadline
 * but keeps feeding its watchdog, so only the "no service" condition is
 * tested, not a watchdog reset. */
static void stall_point(void)
{
    while (esp_timer_get_time() < atomic_load(&stall_until_us)) {
        vTaskDelay(pdMS_TO_TICKS(10));
        watchdog_feed();
    }
}
#endif

static void execute(roundie_io_line_t *item)
{
#if CONFIG_ROUNDIE_DEV_ELF
    if (strncmp(item->line, "!RP1 ", 5) == 0) {
        roundie_package_command(item->line, item->discard);
    } else if (strncmp(item->line, "!RF1 ", 5) == 0) {
        roundie_face_command(item->line, item->discard);
    } else if (strncmp(item->line, "!RE1 ", 5) == 0) {
        roundie_elf_command(item->line, item->discard);
    }
#else
    (void)item;
#endif
}

/* A deadline of a transfer or a lifecycle may be pending (IO_HEARTBEAT_MS). */
static bool transfer_pending(void)
{
    roundie_watchface_status_t face;
    roundie_watchface_status(&face);
    return face.phase != ROUNDIE_WATCHFACE_IDLE || roundie_app_runtime_upload_busy() || roundie_elf_busy();
}

static void io_worker(void *argument)
{
    (void)argument;
    roundie_storage_owner_set();
    /* Same rule as system_worker: a stall resets into BootGuard instead of
     * silently removing packages, faces and the launcher. */
    esp_err_t watchdog_error = esp_task_wdt_add(NULL);
    if (watchdog_error != ESP_OK) {
        ESP_LOGE(TAG, "Watchdog: %s", esp_err_to_name(watchdog_error));
    }
    /* Home is the system WatchFaceHost (docs/watch-face-platform.md). The one
     * normal trial after Safe Mode starts on the list and shows only the
     * built-in face: no installed face may have caused the failure again. */
    roundie_boot_status_t boot_status;
    roundie_boot_status(&boot_status);
    roundie_app_runtime_faces_init(boot_status.trial);
    roundie_launcher_set_home_face(!boot_status.trial);
    static roundie_io_line_t item;
    bool more = false;
    bool importing = false;
    for (;;) {
        if (watchdog_error == ESP_OK) {
            watchdog_feed();
        }
#if CONFIG_ROUNDIE_DEV_ELF
        stall_point();
#endif
        /* Queued lines, ABI 4 storage operations (section 12.12) and
         * application log lines run back to back. Otherwise the wait ends at
         * a wake: the notification count keeps one given after the checks
         * below, so none is lost. */
        if (!more) {
            uint32_t wait_ms = transfer_pending() ? IO_HEARTBEAT_MS : IO_IDLE_HEARTBEAT_MS;
            if (importing) {
                wait_ms = IO_IMPORT_STEP_MS;
            }
            TickType_t wait = pdMS_TO_TICKS(wait_ms);
            (void)ulTaskNotifyTake(pdTRUE, wait);
        }
        bool received = xQueueReceive(queue, &item, 0) == pdTRUE;
        park_point();
        roundie_storage_claim_io_enter();
        if (received) {
            execute(&item);
        }
        roundie_app_runtime_poll(esp_timer_get_time());
        importing = roundie_storage_import_poll(esp_timer_get_time());
        roundie_launcher_poll(roundie_app_runtime_allowed(), roundie_app_runtime_upload_busy());
        more = roundie_elf_storage4_poll();
        more = roundie_elf_draw4_poll() || more;
        more = roundie_elf_log_poll() || more;
        more = received || more; /* another line may be queued */
        roundie_storage_claim_io_leave();
    }
}
#endif

void roundie_io_worker_stall(uint32_t stall_ms)
{
#if CONFIG_ROUNDIE_APP_RUNTIME && CONFIG_ROUNDIE_DEV_ELF
    atomic_store(&stall_until_us, esp_timer_get_time() + (int64_t)stall_ms * 1000);
    ESP_LOGW(TAG, "Development stall for %" PRIu32 " ms", stall_ms);
#else
    (void)stall_ms;
#endif
}

uint32_t roundie_io_worker_park_request(void)
{
    uint32_t epoch = atomic_load(&park_epoch) + 1U;
    epoch = epoch != 0 ? epoch : 1U;
    /* The flag first: io_worker never publishes the new epoch and then leaves. */
    atomic_store(&park_requested, true);
    atomic_store(&park_epoch, epoch);
#if CONFIG_ROUNDIE_DEV_ELF
    atomic_store(&park_requested_us, esp_timer_get_time());
#endif
    if (task != NULL) {
        xSemaphoreGive(resume_signal); /* already parked: acknowledge now */
        roundie_io_worker_wake();      /* else it parks at its next park point */
    }
    return epoch;
}

bool roundie_io_worker_parked(uint32_t epoch)
{
    if (task == NULL) {
        return true;
    }
    if (atomic_load(&parked_epoch) != epoch) {
        return false;
    }
#if CONFIG_ROUNDIE_DEV_ELF
    /* A sleep step and a blocking park both count here (RS1 IOSTAT). */
    int64_t started = atomic_exchange(&park_requested_us, 0);
    if (started != 0) {
        int64_t waited = esp_timer_get_time() - started;
        atomic_fetch_add(&park_count, 1);
        if (waited > atomic_load(&park_max_us)) {
            atomic_store(&park_max_us, waited);
        }
    }
#endif
    return true;
}

bool roundie_io_worker_park(int64_t timeout_us)
{
    if (task == NULL) {
        return true;
    }
    int64_t deadline = esp_timer_get_time() + timeout_us;
    uint32_t epoch = roundie_io_worker_park_request();
    while (!roundie_io_worker_parked(epoch)) {
        if (esp_timer_get_time() >= deadline) {
            roundie_io_worker_resume();
#if CONFIG_ROUNDIE_DEV_ELF
            atomic_fetch_add(&park_timeouts, 1);
#endif
            ESP_LOGW(TAG, "Park timed out after %lld us", (long long)timeout_us);
            return false;
        }
        vTaskDelay(1);
    }
    return true;
}

void roundie_io_worker_resume(void)
{
    if (task == NULL) {
        return;
    }
    atomic_store(&park_requested, false);
    xSemaphoreGive(resume_signal);
}

esp_err_t roundie_io_worker_start(void)
{
#if CONFIG_ROUNDIE_APP_RUNTIME
    roundie_storage_claim_init();
    roundie_storage_owner_set(); /* the main task until io_worker takes over */
#if CONFIG_ROUNDIE_DEV_ELF
    roundie_io_set_access_guard(storage_guard);
#endif
    resume_signal = xSemaphoreCreateBinary();
    queue = xQueueCreate(IO_QUEUE_LENGTH, sizeof(roundie_io_line_t));
    if (resume_signal == NULL || queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    roundie_io_set_chunk_hook(park_point);
    roundie_elf_set_worker_wake(roundie_io_worker_wake);
    roundie_launcher_set_wake(roundie_io_worker_wake);
    roundie_watchface_set_wake(roundie_io_worker_wake);
    if (xTaskCreate(io_worker, "io_worker", IO_WORKER_STACK, NULL, IO_WORKER_PRIORITY, &task) != pdPASS) {
        roundie_io_set_chunk_hook(NULL);
        vQueueDelete(queue);
        queue = NULL;
        return ESP_ERR_NO_MEM;
    }
#endif
    return ESP_OK;
}

#if CONFIG_ROUNDIE_APP_RUNTIME && CONFIG_ROUNDIE_DEV_ELF
static _Atomic int64_t burn_until_us;

/* Development load (RS1 BURN): spins without blocking until the deadline. */
static void burn_task(void *argument)
{
    (void)argument;
    while (esp_timer_get_time() < atomic_load(&burn_until_us)) {
    }
    vTaskDelete(NULL);
}

static void dev_reply(const char *id, int code, const char *body)
{
    char reply[288];
    int length = snprintf(reply, sizeof(reply), "\n!RS1 %s %d {\"format\":1,%s}\n", id, code, body);
    if (length > 0 && (size_t)length < sizeof(reply)) {
        usb_serial_jtag_write_bytes(reply, (size_t)length, pdMS_TO_TICKS(100));
    }
}
#endif

bool roundie_io_worker_dev_command(const char *operation, const char *id)
{
#if CONFIG_ROUNDIE_APP_RUNTIME && CONFIG_ROUNDIE_DEV_ELF
    char body[240];
    if (strcmp(operation, "IOSTAT") == 0 || strcmp(operation, "IOSTAT RESET") == 0) {
        snprintf(body, sizeof(body),
                 "\"iodev\":\"IOSTAT\",\"feed_gap_max_us\":%lld,\"parks\":%" PRIu32
                 ",\"park_max_us\":%lld,\"park_timeouts\":%" PRIu32 ",\"priority\":%u"
                 ",\"gui_gap_max_us\":%lld,\"system_gap_max_us\":%lld",
                 (long long)atomic_load(&feed_gap_max_us), atomic_load(&park_count),
                 (long long)atomic_load(&park_max_us), atomic_load(&park_timeouts),
                 task != NULL ? (unsigned)uxTaskPriorityGet(task) : 0U,
                 (long long)roundie_watchdog_gap_max_us(ROUNDIE_WATCHDOG_GAP_GUI),
                 (long long)roundie_watchdog_gap_max_us(ROUNDIE_WATCHDOG_GAP_SYSTEM));
        if (operation[6] != '\0') {
            roundie_watchdog_gap_clear();
            atomic_store(&feed_gap_max_us, 0);
            atomic_store(&park_count, 0);
            atomic_store(&park_max_us, 0);
            atomic_store(&park_timeouts, 0);
        }
        dev_reply(id, 0, body);
        return true;
    }
    if (strcmp(operation, "IOPARK") == 0) {
        int64_t started = esp_timer_get_time();
        bool ok = roundie_io_worker_park(ROUNDIE_IO_PARK_TIMEOUT_US);
        int64_t waited = esp_timer_get_time() - started;
        if (ok) {
            roundie_io_worker_resume();
        }
        snprintf(body, sizeof(body), "\"iodev\":\"IOPARK\",\"parked\":%d,\"park_us\":%lld",
                 ok ? 1 : 0, (long long)waited);
        dev_reply(id, ok ? 0 : 1, body);
        return true;
    }
    unsigned burn_ms = 0;
    unsigned core = 0;
    unsigned priority = 0;
    char tail = 0;
    if (sscanf(operation, "BURN %u %u %u%c", &burn_ms, &core, &priority, &tail) == 3) {
        /* Below system_worker (4) and under the 10 s watchdog, so RS1 stays
         * served and the IDLE watchdogs do not fire. */
        bool valid = burn_ms >= 1U && burn_ms <= 8000U && core <= 2U && priority >= 1U && priority <= 3U &&
            esp_timer_get_time() >= atomic_load(&burn_until_us);
        int started = 0;
        if (valid) {
            atomic_store(&burn_until_us, esp_timer_get_time() + (int64_t)burn_ms * 1000);
            for (unsigned target = 0; target < 2U; target++) {
                if (core == 2U || core == target) {
                    started += xTaskCreatePinnedToCore(burn_task, "dev_burn", 2048, NULL, priority, NULL,
                                                       (BaseType_t)target) == pdPASS;
                }
            }
        }
        snprintf(body, sizeof(body), "\"iodev\":\"BURN\",\"started\":%d", started);
        dev_reply(id, started > 0 ? 0 : 1, body);
        return true;
    }
#else
    (void)operation;
    (void)id;
#endif
    return false;
}
