#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "roundie_elf_validate.h"

typedef enum {
    ROUNDIE_ELF_UNLOADED, ROUNDIE_ELF_LOADING, ROUNDIE_ELF_READY,
    ROUNDIE_ELF_RUNNING, ROUNDIE_ELF_STOPPING, ROUNDIE_ELF_UNLOADING,
    ROUNDIE_ELF_INITIALIZED, ROUNDIE_ELF_STARTING, ROUNDIE_ELF_SUSPENDING,
    ROUNDIE_ELF_SUSPENDED, ROUNDIE_ELF_RESUMING, ROUNDIE_ELF_STOPPED,
    /* Section 8.4 step 6 timed out: the ELF and its memory are quarantined
     * until every hold is released; launching is refused meanwhile. */
    ROUNDIE_ELF_UNLOAD_BLOCKED,
} roundie_elf_state_t;

#define ROUNDIE_ELF_EVENT_CAPACITY 8U
/* The core the Application Executor is pinned to (firmware-internal, not
 * part of the application ABI). Producers that post to the executor at a
 * high rate may pin themselves here (docs/device-services.md section 12.9). */
#define ROUNDIE_ELF_EXECUTOR_CORE 1
typedef enum {
    ROUNDIE_ELF_SUSPEND = 1, ROUNDIE_ELF_RESUME, ROUNDIE_ELF_STOP, ROUNDIE_ELF_UNLOAD,
} roundie_elf_control_t;

typedef struct {
    uint32_t internal_free;
    uint32_t internal_largest;
    uint32_t psram_free;
    uint32_t exec_free; /* Heap used by loader code allocation (PSRAM in 3A),
                        * not a claim that every byte of that heap executes. */
    uint32_t exec_largest;
} roundie_elf_memory_t;

typedef struct {
    roundie_elf_state_t state;
    uint32_t instance;
    uint32_t completed;
    int64_t completed_us; /* Monotonic unload completion; input retirement follows. */
    uint32_t code_bytes;
    uint32_t data_bytes;
    uint32_t alloc_bytes;
    uint32_t alloc_peak;
    uint32_t api_calls;
    uint32_t load_us;
    uint32_t execute_us;
    uint32_t unload_us;
    int loader_result;
    int32_t app_result;
    bool executed;
    bool over_budget;
    uint32_t abi_version;
    uint32_t callbacks;
    uint32_t callback_max_us;
    uint32_t init_us;
    uint32_t suspend_us;
    uint32_t resume_us;
    uint32_t shutdown_us;
    uint32_t events_delivered;
    uint32_t timers_delivered;
    uint32_t batches_cut;    /* ABI 4 batches ended by CONFIG_ROUNDIE_REP4_BATCH_US */
    uint32_t users_delivered;
    uint32_t ui_delivered;
    uint32_t last_value;
    uint32_t latency_max_us;
    uint32_t queue_depth;
    uint32_t events_dropped;
    uint32_t events_coalesced;
    uint32_t events_rejected;
    uint32_t resources_acquired;
    uint32_t resources_released;
    uint32_t resources_reclaimed;
    uint32_t resources_outstanding;
    uint32_t timer_handle;
    uint32_t subscriptions;
    uint32_t control_submitted;
    uint32_t control_completed;
    int32_t control_result;
    uint32_t holds;          /* ABI 4 owners that may still read application memory */
    uint32_t unload_blocked; /* UNLOAD_BLOCKED entries since boot */
    uint32_t ack_wait_us;    /* section 8.4 step 6: this unload's wait for the last hold */
    uint32_t ack_wait_max_us; /* the longest such wait since boot */
    uint32_t detached_submitted; /* operations this instance submitted in on_stop/on_destroy (section 8.3) */
    char error[ROUNDIE_ELF_ERROR_SIZE];
    roundie_elf_memory_t before;
    roundie_elf_memory_t relocated;
    roundie_elf_memory_t during;
    roundie_elf_memory_t after;
} roundie_elf_status_t;

/* Single system worker owns staging/Flash policy. No initialization on boot.
 * Submission transfers input ONLY on ESP_OK. RUN accepts only ABI 1; START
 * accepts ABI 2/3. Controls acknowledge admission; observe completion via
 * control_completed/result. No synchronous waiting for application callbacks. */
esp_err_t roundie_elf_submit(uint8_t *bytes, size_t size);
esp_err_t roundie_elf_start(uint8_t *bytes, size_t size);
esp_err_t roundie_elf_control(uint32_t instance, roundie_elf_control_t operation);
esp_err_t roundie_elf_post(uint32_t instance, uint32_t value);
bool roundie_elf_busy(void);

/* ABI 4 asynchronous operations (spec section 8.2; internal service API, not
 * REP ABI). Executor side, from a service function called by the instance:
 * submit, cancel and find. A worker names the operation by its token from any
 * task: begin before the work (anything but REP_OK means do not start), poll
 * should_stop between bounded steps, then finish exactly once. finish REP_OK:
 * the service keeps its results for the token until released() is called for
 * it; any other result: nobody will read them, the worker frees them now.
 * Inputs are copied at submission, so a worker never touches application
 * memory and operations never delay unload (section 8.4 step 6).
 *
 * Detached operations (section 8.3): begin's *detached is true when the
 * handle is gone (closed, the instance stopped, or submit_detached) and the
 * operation was not cancelled; the service runs it only when its effect
 * matters without a reader (a write, not a read). submit_detached is for
 * the instance's on_stop and on_destroy only (REP_ERR_STOPPING otherwise): an
 * operation with no handle whose result nobody receives. */
int32_t roundie_elf_op_submit(uint32_t instance, uint16_t service, uint32_t *handle, uint32_t *token);
int32_t roundie_elf_op_submit_detached(uint32_t instance, uint16_t service, uint32_t *token);
int32_t roundie_elf_op_cancel(uint32_t instance, uint16_t service, uint32_t handle);
int32_t roundie_elf_op_find(uint32_t instance, uint16_t service, uint32_t handle, uint32_t *token,
                            bool *finished);
int32_t roundie_elf_op_begin(uint32_t token, bool *detached);
bool roundie_elf_op_should_stop(uint32_t token);
int32_t roundie_elf_op_finish(uint32_t token, int32_t result, uint32_t revision, const void *payload,
                              uint32_t length);

/* Section 10.1 for a service function: true when instance is the ABI 4
 * instance in its callback and [pointer, pointer + bytes) is memory it lent
 * for this call (image data, its allocations or its callback stack); with
 * writable, memory the service may also write. bytes > 0. */
bool roundie_elf_app_range(uint32_t instance, const void *pointer, uint32_t bytes, bool writable);


/* ABI 4 storage service (section 12.12). bind: by the owner of /storage
 * before an application starts, the directory of its private files, or NULL
 * or "" for none (calls then fail with REP_ERR_UNAVAILABLE). poll: by that
 * owner, runs at most one queued operation with bounded VFS calls; true when
 * it ran one (poll again soon). */
void roundie_elf_storage4_bind(const char *directory);
/* Section 3.5: whether this firmware meets the REQUIRED declarations of an
 * ABI 4 .rep.abi record (service, major, minor, features, install-time
 * permissions). Parses the record first. Launch runs the same check; package
 * installation calls this. Any task. */
bool roundie_elf_manifest_supported(const void *bytes, size_t size, char error[ROUNDIE_ELF_ERROR_SIZE]);
#ifndef ROUNDIE_APP_DATA_DIRECTORY
#define ROUNDIE_APP_DATA_DIRECTORY "/storage/app-data" /* one directory per application id */
#endif
bool roundie_elf_storage4_poll(void);
/* Set once at start (E5b): `wake` is called, from any task and with no lock
 * held, when work for the storage and log worker appears (a storage job, a
 * log line) and on every lifecycle state change, which the worker observes
 * for the launcher. The worker then needs no periodic poll for them. */
void roundie_elf_set_worker_wake(void (*wake)(void));
/* Storage jobs queued or running, of any instance (detached ones included).
 * While nonzero an accepted write may not be on Flash yet: a planned restart,
 * OTA, USB storage mode or sleep waits for 0 (section 8.3). Any task. */
uint32_t roundie_elf_storage4_pending(void);
/* Writes up to ROUNDIE_ELF_LOG_POLL_LINES queued application log lines to
 * the console; true if more remain. Called by one worker (io_worker on the
 * board): an application's log call only queues the line, because console
 * output waits for the UART (docs/device-services.md section 11). */
#define ROUNDIE_ELF_LOG_POLL_LINES 8U
bool roundie_elf_log_poll(void);

/* Section 8.4 step 6: an owner that may read application-visible memory
 * (a lent buffer, a session) holds the instance from any task. Unload waits
 * up to CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US for the holds, then enters
 * ROUNDIE_ELF_UNLOAD_BLOCKED and never frees that memory until the last
 * release. acquire fails unless the instance is ABI 4 and not stopping. */
bool roundie_elf_hold_acquire(uint32_t instance);
void roundie_elf_hold_release(uint32_t instance);

/* Executor stack guard across light sleep (M8-B; internal Core API, not REP
 * ABI). The power manager calls recheck before every light sleep; the
 * executor then rechecks and re-arms the guard before native code runs again.
 * A failed recheck disables native applications until restart (fail closed). */
typedef enum {
    ROUNDIE_ELF_GUARD_PENDING, /* executor not created yet: armed at creation */
    ROUNDIE_ELF_GUARD_ARMED,
    ROUNDIE_ELF_GUARD_FAILED,
} roundie_elf_guard_state_t;

typedef struct {
    roundie_elf_guard_state_t state;
    bool recheck_pending; /* a sleep happened; no native code has run since */
    uint32_t checks;
    uint32_t failures;
    uint32_t lost; /* ROUNDIE_ELF_GUARD_LOST_* bits of the last recheck */
} roundie_elf_guard_status_t;

void roundie_elf_guard_recheck(void);
void roundie_elf_guard_status(roundie_elf_guard_status_t *out);

/* App storage (rep_storage_v1), worker only, while roundie_elf_busy() is false.
 * set gives the next submitted instance its stored blob; it fails while a
 * written blob has not been taken. clear withdraws it after a failed
 * submission. take returns true, once, if the last instance wrote its blob,
 * copying up to REP_STORAGE_CAPACITY (rep/rep_storage_v1.h) bytes. */
bool roundie_elf_storage_set(const void *data, size_t length);
void roundie_elf_storage_clear(void);
bool roundie_elf_storage_take(void *data, size_t *length);
void roundie_elf_status(roundie_elf_status_t *out);
void roundie_elf_set_allowed(bool allowed);

/* Soft callback budget (docs/app-lifecycle.md). A callback is timed after it
 * returns; native code cannot be interrupted, so exceeding the budget is
 * counted, never enforced. Near-budget callbacks (80 % of it and more) are
 * counted separately. The default here; CONFIG_ROUNDIE_REP4_CALLBACK_BUDGET_US
 * sets the value for every ABI, and ABI 4 reports it in its limits. */
#define ROUNDIE_ELF_CALLBACK_BUDGET_US 100000U
/* Callback durations: below 1 ms, below 10 ms, below the near threshold,
 * near (up to and including the budget), over the budget. */
#define ROUNDIE_ELF_BUDGET_BUCKETS 5U
typedef struct {
    uint32_t instance;      /* the latest prepared instance */
    uint32_t callbacks;
    uint32_t buckets[ROUNDIE_ELF_BUDGET_BUCKETS];
    uint32_t callback_max_us;
    uint32_t latency_max_us; /* post to dispatch of queued events */
    uint32_t queue_peak;
    uint32_t dropped;        /* refused: queue full (backpressure) */
    uint32_t coalesced;
    uint32_t rejected;       /* refused or skipped as stale or not admitted */
    uint32_t discarded;      /* queued, then cleared by stop or suspend */
} roundie_elf_budget_t;
/* Copies of the counters of the current instance (reset when an instance is
 * prepared) and of all instances since boot. Either pointer may be NULL. */
void roundie_elf_budget(roundie_elf_budget_t *instance, roundie_elf_budget_t *boot);

#include "roundie_dispatch_hist.h"
/* The current instance's dispatch histograms; defined only with
 * CONFIG_ROUNDIE_DISPATCH_HISTOGRAM (diagnostic option). Consistent
 * only once the instance no longer runs callbacks: copied in pieces. False
 * when the PSRAM block could not be allocated. */
bool roundie_elf_dispatch_snapshot(roundie_dispatch_snapshot_t *out);

/* Local wall time for REP3_CAP_CLOCK applications. The source is sampled by the
 * executor at most once per second, outside native callbacks; it returns false
 * while wall time is not valid. revision changes on time sync or zone change. */
typedef struct {
    int64_t monotonic_us; /* esp_timer time at which the fields below hold */
    uint32_t days;        /* local days since 1970-01-01 */
    uint32_t ms_of_day;   /* local milliseconds since midnight */
    uint32_t revision;
} roundie_elf_clock_t;
typedef bool (*roundie_elf_clock_source_t)(roundie_elf_clock_t *out);
/* Before the executor starts; NULL disables clock events. */
void roundie_elf_set_clock_source(roundie_elf_clock_source_t source);
/* Before the executor starts: reported by ABI 4 core.system_info(). */
void roundie_elf_set_firmware_version(const char *version);

#if ROUNDIE_TARGET_LINUX_X64
/* Desktop executor: monotonic time at which its current manager call (load,
 * callback, lifecycle step) began, 0 while idle. Nothing stops native code
 * that does not return; the desktop reports it instead. Any thread. */
int64_t roundie_elf_executor_busy_since(void);
/* Virtual time (desktop): wake the executor now; true when it has no request,
 * control or event left and its last step saw now_us (or nothing is loaded). */
void roundie_elf_executor_kick(void);
bool roundie_elf_executor_settled(int64_t now_us);
/* Fault reports (desktop): the loaded image's address range, false when none
 * is loaded, and whether the calling thread is the executor. Both are
 * async-signal-safe. */
bool roundie_elf_image_range(uintptr_t *begin, uintptr_t *end);
bool roundie_elf_on_executor(void);
#endif
/* Development builds only (CONFIG_ROUNDIE_DEV_PACKAGES): the executor sleeps
 * this long between taking a UI event from the mailbox and on_event; 0 is off.
 * A diagnostic for the STOP/on_event race (docs/baseline/e0-1.85b.md §11). */
void roundie_elf_debug_delivery_delay(uint32_t ms);
/* Development builds only: timer events posted by the executor and the longest
 * gap between two of them (µs) since the previous call, which clears both. */
void roundie_elf_debug_tick_gap(uint32_t *ticks, uint32_t *gap_max_us);
