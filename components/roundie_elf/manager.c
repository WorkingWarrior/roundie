#include "manager_private.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_log.h"
#include "loader.h"
#include "roundie_platform.h"
#include "rep/rep_app.h"
#include "rep/rep_app_v2.h"
#include "rep/rep_storage_v1.h"
#include "rep/rep_audio_v1.h"
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_AUDIO
#include "roundie_audio.h"
#endif
#include "roundie_app_ui.h"
#include "rep/rep4.h"
#include "rep4_core.h"
#include "rep4_struct.h"
#include "roundie_trace.h"
#include "log_ring.h"
#include "roundie_elf_manifest.h"
#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
#include "esp_heap_caps.h"
#include "roundie_dispatch_hist.h"
#endif

/* ABI 4 limits (docs/device-services.md section 9.5): applications read them
 * from core limits(). The values are placeholders until F8 measures them per
 * board; Kconfig sets them on the device, these defaults serve host builds. */
#ifndef CONFIG_ROUNDIE_REP4_TIMER_QUOTA
#define CONFIG_ROUNDIE_REP4_TIMER_QUOTA 4
#endif
#ifndef CONFIG_ROUNDIE_REP4_TIMER_MIN_PERIOD_US
#define CONFIG_ROUNDIE_REP4_TIMER_MIN_PERIOD_US 50000
#endif
#ifndef CONFIG_ROUNDIE_REP4_HEAP_QUOTA_BYTES
#define CONFIG_ROUNDIE_REP4_HEAP_QUOTA_BYTES 4096
#endif
#ifndef CONFIG_ROUNDIE_REP4_BATCH_US
#define CONFIG_ROUNDIE_REP4_BATCH_US 4000
#endif
#ifndef CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US
#define CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US 200000
#endif
#ifndef CONFIG_ROUNDIE_REP4_CALLBACK_BUDGET_US
#define CONFIG_ROUNDIE_REP4_CALLBACK_BUDGET_US ROUNDIE_ELF_CALLBACK_BUDGET_US
#endif
/* One soft budget for every ABI: the one ABI 4 limits report is the one
 * the executor counts and warns about. Near is 80 % of it. */
#define CALLBACK_BUDGET_US ((uint32_t)CONFIG_ROUNDIE_REP4_CALLBACK_BUDGET_US)
#define CALLBACK_NEAR_US (CALLBACK_BUDGET_US / 5U * 4U)
/* Guaranteed alignment of core alloc(): the system heap's minimum. */
#define CORE4_ALLOC_ALIGNMENT 4U
/* Bookkeeping before each ABI 4 block; a multiple of every heap alignment. */
#define CORE4_BLOCK_HEADER 16U

static roundie_lock_t lock = ROUNDIE_LOCK_INITIALIZER;

/* Section 8.4 step 6, under the lock. */
static uint32_t holds;
static uint32_t holds_instance;
static int64_t ack_deadline_us; /* executor only; 0 while not waiting */
static uint32_t unload_blocked_total;
/* Application log lines on their way to the console (log_ring.h). */
static log_ring_t log_ring;
static int64_t ack_started_us;     /* executor only; 0 while not waiting */
static uint32_t ack_wait_max_us;   /* since boot */
static roundie_elf_status_t status;
static roundie_elf_status_t snapshot;
static atomic_bool allowed;
static roundie_thread_t executor = ROUNDIE_THREAD_NONE;
static bool callback_active;
static bool loader_initialized;
static bool lifecycle_initialized;
static bool lifecycle_started;
static bool lifecycle_stopped;
static rep_descriptor_v2_t lifecycle;
static bool ui_owned;
static bool round_ui; /* descriptor required REP3_CAP_ROUND_UI */
#if CONFIG_ROUNDIE_DEV_PACKAGES
static atomic_uint debug_delivery_delay_ms;

void roundie_elf_debug_delivery_delay(uint32_t ms)
{
    atomic_store(&debug_delivery_delay_ms, ms);
}

/* Timer posts and the longest gap between two of them; written only by the
 * executor, read and cleared by the diagnostic command. */
static atomic_uint debug_ticks;
static atomic_uint debug_tick_gap_max_us;
static int64_t debug_tick_last_us;

static void debug_tick(int64_t now_us)
{
    if (debug_tick_last_us != 0) {
        uint32_t gap = (uint32_t)(now_us - debug_tick_last_us);
        if (gap > atomic_load(&debug_tick_gap_max_us)) {
            atomic_store(&debug_tick_gap_max_us, gap);
        }
    }
    debug_tick_last_us = now_us;
    atomic_fetch_add(&debug_ticks, 1U);
}

void roundie_elf_debug_tick_gap(uint32_t *ticks, uint32_t *gap_max_us)
{
    *ticks = atomic_exchange(&debug_ticks, 0U);
    *gap_max_us = atomic_exchange(&debug_tick_gap_max_us, 0U);
}
#endif
#if CONFIG_ROUNDIE_AUDIO
/* rep_audio_v1: this instance's stream handle, 0 when none. Executor only. */
static uint32_t audio_stream;
#endif
/* REP3_CAP_CLOCK: executor-only state; the source is set once before start. */
static roundie_elf_clock_source_t clock_source;
static bool clock_app;
static bool clock_sent;
static uint32_t clock_revision;
static int64_t clock_check_us;
static int64_t clock_due_us;
static uint32_t timer_serial;
static uint32_t timer_period_ms;
static int64_t timer_due_us;
/* Producers touch only this mailbox under lock. Lifecycle control has a
 * reserved slot independent of the ordinary FIFO. No callback runs locked. */
static struct {
    rep_event_v2_t events[ROUNDIE_ELF_EVENT_CAPACITY];
    uint32_t head;
    uint32_t count;
    uint32_t acquired;
    uint32_t released;
    uint32_t dropped;
    uint32_t coalesced;
    uint32_t rejected;
    uint32_t submitted;
    uint32_t completed;
    int32_t result;
    roundie_elf_control_t control;
    bool shutdown;
    bool admitting;
} mailbox;
/* ABI 4 queue counters for roundie_elf_status(), under lock; defined with core4. */
static void core4_event_counters(uint32_t *depth, uint32_t *dropped, uint32_t *coalesced);
static void core4_event_counters_rebase(void);
/* Budget counters, under lock: this instance and every instance since boot. */
static roundie_elf_budget_t budget;
static roundie_elf_budget_t budget_boot;
#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
/* Section 10.9 of docs/performance-tracing.md: PSRAM, so the internal heap is
 * untouched; written only by the executor task, under the lock. */
static roundie_dispatch_snapshot_t *dispatch;
#endif
static struct {
    void *pointer;
    uint32_t bytes;
    uint32_t generation;
} allocations[4];
/* ABI 4 SDK allocations: a list with no count limit; heap_quota_bytes covers
 * blocks and their headers. Executor only. */
typedef struct core4_block {
    struct core4_block *next;
    uint32_t bytes;
    uint32_t instance;
} core4_block_t;
_Static_assert(sizeof(core4_block_t) <= CORE4_BLOCK_HEADER, "ABI 4 block header");
static core4_block_t *core4_blocks;
static uint32_t core4_heap_used;

static bool core4_owned(const void *pointer, uint32_t bytes, uint32_t instance)
{
    uintptr_t address = (uintptr_t)pointer;
    for (const core4_block_t *block = core4_blocks; block != NULL; block = block->next) {
        uintptr_t begin = (uintptr_t)block + CORE4_BLOCK_HEADER;
        if (block->instance == instance && address >= begin && address - begin <= block->bytes &&
            bytes <= block->bytes - (address - begin)) {
            return true;
        }
    }
    return false;
}

/* Teardown step 9: every block of the instance, returns how many. */
static uint32_t core4_free_blocks(void)
{
    uint32_t freed = 0;
    while (core4_blocks != NULL) {
        core4_block_t *block = core4_blocks;
        core4_blocks = block->next;
        roundie_elf_loader_free(block);
        freed++;
    }
    core4_heap_used = 0;
    return freed;
}
/* App storage blob. The worker fills it while unloaded (storage_set) and takes
 * it back after unload (storage_take); between them only the executor touches
 * it, inside the instance's callbacks. state() publishes the hand-overs. */
static struct {
    bool available; /* this instance has storage; cleared at unload */
    bool dirty;     /* written since set; kept until the worker takes it */
    uint32_t length;
    uint8_t data[REP_STORAGE_CAPACITY];
} storage;

static roundie_elf_memory_t memory(void)
{
    return roundie_elf_loader_memory();
}

void roundie_elf_status(roundie_elf_status_t *out)
{
    roundie_lock(&lock);
    *out = snapshot;
    out->queue_depth = mailbox.count;
    out->events_dropped = mailbox.dropped;
    out->events_coalesced = mailbox.coalesced;
    out->events_rejected = mailbox.rejected;
    out->resources_acquired += mailbox.acquired;
    out->resources_released += mailbox.released;
    out->resources_outstanding = out->resources_acquired - out->resources_released - out->resources_reclaimed;
    out->control_submitted = mailbox.submitted;
    out->control_completed = mailbox.completed;
    out->control_result = mailbox.result;
    if (out->abi_version == REP4_ABI) {
        core4_event_counters(&out->queue_depth, &out->events_dropped, &out->events_coalesced);
    }
    roundie_unlock(&lock);
    roundie_ui_status_t ui;
    roundie_ui_status(&ui);
    if (out->abi_version == 3) {
        out->resources_acquired += ui.acquired;
        out->resources_released += ui.released;
        out->resources_outstanding += ui.outstanding;
    }
}

static void (*_Atomic worker_wake)(void);

void roundie_elf_set_worker_wake(void (*wake)(void))
{
    atomic_store(&worker_wake, wake);
}

void roundie_elf_worker_wake(void)
{
    void (*wake)(void) = atomic_load(&worker_wake);
    if (wake != NULL) {
        wake();
    }
}

static void state(roundie_elf_state_t next)
{
    roundie_lock(&lock);
    status.state = next;
    snapshot = status;
    roundie_unlock(&lock);
    roundie_elf_worker_wake(); /* the launcher observes transitions (E5b) */
}

bool roundie_elf_busy(void)
{
    roundie_elf_status_t current;
    roundie_elf_status(&current);
    return current.state != ROUNDIE_ELF_UNLOADED || roundie_elf_input_busy();
}

bool roundie_elf_prepare(void)
{
#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
    /* Executor task, the only caller; allocated once, outside the lock. */
    if (dispatch == NULL) {
        dispatch = heap_caps_calloc(1, sizeof(*dispatch), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (dispatch == NULL) {
            ESP_LOGW("elf", "dispatch histograms not allocated");
        }
    }
#endif
    roundie_lock(&lock);
    if (!atomic_load(&allowed) || status.state != ROUNDIE_ELF_UNLOADED || status.instance == UINT32_MAX) {
        roundie_unlock(&lock);
        return false;
    }
    uint32_t instance = status.instance + 1;
    uint32_t completed = status.completed;
    memset(&status, 0, sizeof(status));
    memset(&mailbox, 0, sizeof(mailbox));
    core4_event_counters_rebase();
    memset(&budget, 0, sizeof(budget));
    budget.instance = instance;
    budget_boot.instance = instance;
#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
    if (dispatch != NULL) {
        memset(dispatch, 0, sizeof(*dispatch));
        dispatch->instance = instance;
    }
#endif
    status.instance = instance;
    status.completed = completed;
    status.unload_blocked = unload_blocked_total;
    status.ack_wait_max_us = ack_wait_max_us;
    status.state = ROUNDIE_ELF_LOADING;
    snapshot = status;
    roundie_unlock(&lock);
    roundie_elf_worker_wake();
    return true;
}

void roundie_elf_cancel_prepare(void)
{
    roundie_lock(&lock);
    if (status.state == ROUNDIE_ELF_LOADING) {
        snprintf(status.error, sizeof(status.error), "executor-start-failed");
        status.state = ROUNDIE_ELF_UNLOADED;
        snapshot = status;
    }
    roundie_unlock(&lock);
    roundie_elf_worker_wake();
}

void roundie_elf_set_allowed(bool value)
{
    roundie_lock(&lock);
    atomic_store(&allowed, value);
    if (!value) {
        mailbox.admitting = false;
        mailbox.shutdown = true;
    }
    roundie_unlock(&lock);
    if (!value) {
        roundie_ui_status_t ui;
        roundie_ui_status(&ui);
        roundie_ui_close_admission(ui.generation);
        roundie_elf_wake();
    }
}

void roundie_elf_bind_executor(roundie_thread_t task)
{
    executor = task;
    /* An ABI 3 instance's UI error ends it; the executor does not poll it. */
    roundie_ui_set_error_wake(roundie_elf_wake);
}

static bool owner(uint32_t instance)
{
    return executor != ROUNDIE_THREAD_NONE && roundie_thread_self() == executor && callback_active &&
        instance == status.instance;
}

static bool loaded_range(const void *pointer, uint32_t bytes, bool code)
{
    return roundie_elf_loader_contains(pointer, bytes, code ? ROUNDIE_ELF_REGION_CODE : ROUNDIE_ELF_REGION_DATA);
}

/* The descriptor is input (section 4.3): a later version may append members,
 * which must then be zero here, so an application built against a newer SDK
 * runs only if it needs nothing this firmware does not know. Whole words, in
 * the image, at most REP4_DESCRIPTOR_MAX bytes. */
#define REP4_DESCRIPTOR_MAX 256U
static bool descriptor4_valid(const rep_descriptor_v4_t *descriptor)
{
    if (((uintptr_t)descriptor & 3U) != 0 || !loaded_range(descriptor, sizeof(*descriptor), false)) {
        return false;
    }
    uint32_t size = descriptor->struct_size;
    if (descriptor->abi != REP4_ABI || size < sizeof(*descriptor) || size > REP4_DESCRIPTOR_MAX ||
        (size & 3U) != 0 || !loaded_range(descriptor, size, false)) {
        return false;
    }
    const uint8_t *tail = (const uint8_t *)descriptor;
    for (uint32_t offset = sizeof(*descriptor); offset < size; offset++) {
        if (tail[offset] != 0) {
            return false;
        }
    }
    return true;
}

static bool owned_range(const void *pointer, uint32_t bytes)
{
    uintptr_t address = (uintptr_t)pointer;
    for (unsigned i = 0; i < 4; i++) {
        uintptr_t begin = (uintptr_t)allocations[i].pointer;
        if (allocations[i].generation == status.instance && begin != 0 &&
            address >= begin && address - begin <= allocations[i].bytes &&
            bytes <= allocations[i].bytes - (address - begin)) {
            return true;
        }
    }
    return core4_owned(pointer, bytes, status.instance);
}

static bool writable_range(const void *pointer, uint32_t bytes)
{
    if (roundie_elf_loader_contains(pointer, bytes, ROUNDIE_ELF_REGION_WRITABLE)) {
        return true;
    }
    return owned_range(pointer, bytes);
}

static bool ui_argument(uint32_t instance, const void *pointer, uint32_t bytes)
{
    return owner(instance) && status.abi_version == REP_ABI_V3 && atomic_load(&allowed) &&
        (status.state == ROUNDIE_ELF_READY || status.state == ROUNDIE_ELF_STARTING ||
         status.state == ROUNDIE_ELF_RUNNING) && pointer != NULL &&
        ((uintptr_t)pointer & 3U) == 0 &&
        (loaded_range(pointer, bytes, false) || owned_range(pointer, bytes));
}

/* Version 2 extends version 1 by trailing fields; the prefix is checked first. */
static uint32_t app_ui_create(uint32_t instance, const rep_ui_widget_t *widget)
{
    if (!ui_argument(instance, widget, sizeof(*widget))) {
        return 0;
    }
    rep_ui_widget_v2_t copy = {0};
    if (widget->version == 2) {
        if (!round_ui || !ui_argument(instance, widget, sizeof(copy))) {
            return 0;
        }
        memcpy(&copy, widget, sizeof(copy));
    } else {
        copy.base = *widget;
    }
    status.api_calls++;
    return roundie_ui_create(instance, &copy);
}

static int32_t app_ui_update(uint32_t instance, const rep_ui_update_t *update)
{
    if (!ui_argument(instance, update, sizeof(*update))) {
        return -1;
    }
    rep_ui_update_t copy = *update;
    if (copy.property >= REP_UI_VALUE && !round_ui) {
        return -1; /* VALUE and COLOR belong to the Round UI extension */
    }
    status.api_calls++;
    return roundie_ui_update(instance, &copy);
}

static int32_t app_ui_destroy(uint32_t instance, uint32_t view)
{
    if (!owner(instance) || status.abi_version != REP_ABI_V3 || !atomic_load(&allowed) ||
        status.state != ROUNDIE_ELF_RUNNING) {
        return -1;
    }
    status.api_calls++;
    return roundie_ui_destroy(instance, view);
}

static int32_t app_ui_result(uint32_t instance, rep_ui_result_t *result)
{
    if (!owner(instance) || status.abi_version != REP_ABI_V3 || result == NULL ||
        ((uintptr_t)result & 3U) != 0 || !writable_range(result, sizeof(*result))) {
        return -1;
    }
    /* Version 2 additionally reads one widget's shadow state. */
    bool shadow = result->version == 2;
    uint32_t widget = 0;
    int32_t committed = 0;
    int32_t requested = 0;
    uint32_t pending = 0;
    if (shadow) {
        rep_ui_result_v2_t *extended = (rep_ui_result_v2_t *)result;
        if (!round_ui || result->struct_size != sizeof(*extended) ||
            !writable_range(result, sizeof(*extended))) {
            return -1;
        }
        widget = extended->widget;
        if (widget != 0 && !roundie_ui_shadow(instance, widget, &committed, &requested, &pending)) {
            return -1;
        }
    }
    roundie_ui_status_t ui;
    roundie_ui_status(&ui);
    *result = (rep_ui_result_t){shadow ? 2 : 1, shadow ? sizeof(rep_ui_result_v2_t) : sizeof(*result),
        ui.submitted, ui.applied, ui.failed, ui.pending, ui.error, ui.view};
    if (shadow) {
        rep_ui_result_v2_t *extended = (rep_ui_result_v2_t *)result;
        extended->widget = widget;
        extended->committed = committed;
        extended->requested = requested;
        extended->pending = pending;
    }
    return 0;
}

static int32_t app_log(uint32_t instance, const char *text, uint32_t length)
{
    if (!owner(instance) || text == NULL || length > 160 ||
        (!loaded_range(text, length, false) && !owned_range(text, length))) {
        return -1;
    }
    status.api_calls++;
    (void)log_ring_put(&log_ring, instance, (uint8_t)REP_LOG_INFO, text, length);
    roundie_elf_worker_wake();
    return 0;
}

static uint64_t app_monotonic(uint32_t instance)
{
    if (!owner(instance)) {
        return 0;
    }
    status.api_calls++;
    uint64_t milliseconds = (uint64_t)roundie_time_us() / 1000U;
    ESP_LOGI("rep_app", "instance=%" PRIu32 " uptime_ms=%" PRIu64, instance, milliseconds);
    return milliseconds;
}

static void *app_alloc(uint32_t instance, uint32_t bytes)
{
    if (!owner(instance) || !atomic_load(&allowed) || status.state == ROUNDIE_ELF_STOPPING ||
        status.state == ROUNDIE_ELF_UNLOADING || bytes == 0 || bytes > 4096U - status.alloc_bytes) {
        return NULL;
    }
    for (unsigned i = 0; i < 4; i++) {
        if (allocations[i].pointer == NULL) {
            void *pointer = roundie_elf_loader_alloc(bytes);
            if (pointer != NULL) {
                allocations[i].pointer = pointer;
                allocations[i].bytes = bytes;
                allocations[i].generation = instance;
                status.alloc_bytes += bytes;
                if (status.alloc_bytes > status.alloc_peak) {
                    status.alloc_peak = status.alloc_bytes;
                }
                status.api_calls++;
                status.resources_acquired++;
            }
            return pointer;
        }
    }
    return NULL;
}

static int32_t app_release(uint32_t instance, void *pointer)
{
    if (!owner(instance) || pointer == NULL) {
        return -1;
    }
    for (unsigned i = 0; i < 4; i++) {
        if (allocations[i].pointer == pointer && allocations[i].generation == instance) {
            roundie_elf_loader_free(pointer);
            allocations[i].pointer = NULL;
            status.alloc_bytes -= allocations[i].bytes;
            allocations[i].bytes = 0;
            allocations[i].generation = 0;
            status.api_calls++;
            status.resources_released++;
            return 0;
        }
    }
    return -1;
}

static const rep_api_t api = {
    REP_ABI_VERSION, sizeof(rep_api_t), REP_CAP_LOG | REP_CAP_MONOTONIC | REP_CAP_ALLOC,
    app_log, app_monotonic, app_alloc, app_release,
};

const rep_api_t *rep_abi_v1(uint32_t required_version)
{
    if (required_version != REP_ABI_VERSION || status.abi_version != 1 || !owner(status.instance)) {
        return NULL;
    }
    status.api_calls++;
    return &api;
}

static uint32_t app_timer_start(uint32_t instance, uint32_t period_ms)
{
    if (!owner(instance) || !atomic_load(&allowed) || status.timer_handle != 0 ||
        status.state == ROUNDIE_ELF_STOPPING || status.state == ROUNDIE_ELF_UNLOADING ||
        period_ms < 50 || period_ms > 10000 || timer_serial == UINT32_MAX) {
        return 0;
    }
    status.timer_handle = ++timer_serial;
    timer_period_ms = period_ms;
    timer_due_us = roundie_time_us() + (int64_t)period_ms * 1000;
    status.resources_acquired++;
    return status.timer_handle;
}

static int32_t app_timer_cancel(uint32_t instance, uint32_t handle)
{
    if (!owner(instance) || handle == 0 || status.timer_handle != handle) {
        return -1;
    }
    status.timer_handle = 0;
    timer_period_ms = 0;
    timer_due_us = 0;
    status.resources_released++;
    roundie_lock(&lock);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < mailbox.count; i++) {
        rep_event_v2_t event = mailbox.events[(mailbox.head + i) % ROUNDIE_ELF_EVENT_CAPACITY];
        if (event.type == REP2_EVENT_TIMER && event.value == handle) {
            mailbox.released++;
        } else {
            mailbox.events[(mailbox.head + kept) % ROUNDIE_ELF_EVENT_CAPACITY] = event;
            kept++;
        }
    }
    mailbox.count = kept;
    roundie_unlock(&lock);
    return 0;
}

static const rep_api_v2_t api_v2 = {
    REP_ABI_V2, sizeof(rep_api_v2_t), REP_CAP_LOG | REP_CAP_MONOTONIC | REP_CAP_ALLOC | REP2_CAP_TIMER,
    app_log, app_monotonic, app_alloc, app_release, app_timer_start, app_timer_cancel,
};

const rep_api_v2_t *rep_abi_v2(uint32_t required_version)
{
    if (required_version != REP_ABI_V2 || status.abi_version != 2 || !owner(status.instance)) {
        return NULL;
    }
    status.api_calls++;
    return &api_v2;
}

static const rep_api_v3_t api_v3 = {
    REP_ABI_V3, sizeof(rep_api_v3_t), REP_CAP_LOG | REP_CAP_MONOTONIC | REP_CAP_ALLOC |
        REP2_CAP_TIMER | REP3_CAP_UI | REP3_CAP_ROUND_UI | REP3_CAP_CLOCK,
    app_log, app_monotonic, app_alloc, app_release, app_timer_start, app_timer_cancel,
    app_ui_create, app_ui_update, app_ui_destroy, app_ui_result,
};

const rep_api_v3_t *rep_abi_v3(uint32_t required_version)
{
    if (required_version != REP_ABI_V3 || status.abi_version != REP_ABI_V3 || !owner(status.instance)) {
        return NULL;
    }
    status.api_calls++;
    return &api_v3;
}

static bool storage_owner(uint32_t instance)
{
    return owner(instance) && status.abi_version == REP_ABI_V3 && storage.available;
}

static int32_t app_storage_read(uint32_t instance, void *buffer, uint32_t capacity)
{
    if (!storage_owner(instance) || capacity < storage.length) {
        return -1;
    }
    if (storage.length != 0) {
        if (buffer == NULL || !writable_range(buffer, storage.length)) {
            return -1;
        }
        memcpy(buffer, storage.data, storage.length);
    }
    status.api_calls++;
    return (int32_t)storage.length;
}

static int32_t app_storage_write(uint32_t instance, const void *data, uint32_t length)
{
    if (!storage_owner(instance) || length > REP_STORAGE_CAPACITY) {
        return -1;
    }
    if (length != 0) {
        if (data == NULL || (!loaded_range(data, length, false) && !owned_range(data, length))) {
            return -1;
        }
        memcpy(storage.data, data, length);
    }
    storage.length = length;
    storage.dirty = true;
    status.api_calls++;
    return 0;
}

static const rep_storage_v1_t storage_v1 = {
    REP_STORAGE_V1, sizeof(rep_storage_v1_t), REP_STORAGE_CAPACITY, app_storage_read, app_storage_write,
};

const rep_storage_v1_t *rep_storage_v1(uint32_t required_version)
{
    if (required_version != REP_STORAGE_V1 || !storage_owner(status.instance)) {
        return NULL;
    }
    status.api_calls++;
    return &storage_v1;
}

#if CONFIG_ROUNDIE_AUDIO
static bool audio_owner(uint32_t instance, uint32_t stream)
{
    return owner(instance) && status.abi_version == REP_ABI_V3 && stream != 0 && stream == audio_stream;
}

static uint32_t app_audio_open(uint32_t instance, uint32_t sample_rate, uint32_t channels, uint32_t volume_percent)
{
    if (!owner(instance) || status.abi_version != REP_ABI_V3 || audio_stream != 0 ||
        status.state == ROUNDIE_ELF_STOPPING || status.state == ROUNDIE_ELF_UNLOADING ||
        channels > 2U || volume_percent > 100U) {
        return 0;
    }
    audio_stream = roundie_audio_stream_open(instance, sample_rate, (uint8_t)channels, (uint8_t)volume_percent);
    if (audio_stream != 0) {
        status.resources_acquired++;
    }
    status.api_calls++;
    return audio_stream;
}

static int32_t app_audio_writable(uint32_t instance, uint32_t stream)
{
    if (!audio_owner(instance, stream)) {
        return -1;
    }
    return roundie_audio_stream_writable(stream);
}

static int32_t app_audio_write(uint32_t instance, uint32_t stream, const void *pcm, uint32_t bytes)
{
    if (!audio_owner(instance, stream)) {
        return -1;
    }
    if (bytes == 0) {
        return 0;
    }
    /* The ring copies the samples before this returns; no app pointer is kept. */
    if (pcm == NULL || (!loaded_range(pcm, bytes, false) && !owned_range(pcm, bytes))) {
        return -1;
    }
    status.api_calls++;
    return roundie_audio_stream_write(stream, pcm, bytes);
}

static int32_t app_audio_close(uint32_t instance, uint32_t stream, uint32_t drain)
{
    if (!audio_owner(instance, stream)) {
        return -1;
    }
    roundie_audio_stream_close(stream, drain != 0U);
    audio_stream = 0;
    status.resources_released++;
    status.api_calls++;
    return 0;
}

static const rep_audio_v1_t audio_v1 = {
    REP_AUDIO_V1, sizeof(rep_audio_v1_t), ROUNDIE_AUDIO_RING_BYTES,
    app_audio_open, app_audio_writable, app_audio_write, app_audio_close,
};
#endif

const rep_audio_v1_t *rep_audio_v1(uint32_t required_version)
{
#if CONFIG_ROUNDIE_AUDIO
    roundie_audio_status_t audio;
    roundie_audio_status(&audio);
    if (required_version != REP_AUDIO_V1 || !owner(status.instance) || status.abi_version != REP_ABI_V3 ||
        !audio.initialized) {
        return NULL;
    }
    status.api_calls++;
    return &audio_v1;
#else
    (void)required_version;
    return NULL;
#endif
}

/* Executor only: the instance's stream is discarded when it stops or unloads.
 * The ring holds copies, so nothing refers to app memory afterwards. */
static void release_audio(void)
{
#if CONFIG_ROUNDIE_AUDIO
    if (!roundie_audio_release_owner(status.instance, 200)) {
        ESP_LOGW("elf", "Audio stream of instance %" PRIu32 " not yet released", status.instance);
    }
    if (audio_stream != 0) {
        audio_stream = 0;
        status.resources_reclaimed++;
    }
#endif
}

/* ---- ABI 4 core v1 (docs/device-services.md sections 4.4, 12.1, 13) ----
 * Executor only, inside a callback of the instance; otherwise
 * REP_ERR_INVALID. The state behind it is rep4_core.c. Pointer arguments are
 * 4-byte aligned (log text excepted) and lie in the loaded image or an SDK
 * allocation, never on the executor stack. */
/* Executor-side calls change core4 under the lock, because workers finish
 * operations from other tasks (section 8.2). */
static rep4_core_t core4;
static bool core4_ready;
/* The queue's totals run since boot; status reports this instance's share. */
static uint32_t core4_dropped_base;
static uint32_t core4_coalesced_base;

static void core4_event_counters(uint32_t *depth, uint32_t *dropped, uint32_t *coalesced)
{
    const rep4_event_queue_t *queue = &core4.events;
    uint32_t pending = queue->stream_count;
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        if (queue->records[i].state == REP4_RECORD_PENDING) {
            pending++;
        }
    }
    *depth = pending;
    *dropped = queue->total_dropped - core4_dropped_base;
    *coalesced = queue->total_coalesced - core4_coalesced_base;
}

static void core4_event_counters_rebase(void)
{
    core4_dropped_base = core4.events.total_dropped;
    core4_coalesced_base = core4.events.total_coalesced;
}

static void core4_released(void);
static roundie_elf_manifest_t manifest4;
static rep_descriptor_v4_t lifecycle4;
static char firmware_version[32];
/* The executor stack of the running ABI 4 callback reaches from a core
 * function's own frame up to the frame that called the application (stacks
 * grow down on every supported target). Memory there is live for the whole
 * call, so a borrowed-for-the-call buffer may be an application local
 * (section 4.4). 0 outside a callback. */
static uintptr_t callback_stack_top;

static bool callback_stack(const void *pointer, uint32_t bytes)
{
    uintptr_t low = (uintptr_t)__builtin_frame_address(0);
    uintptr_t address = (uintptr_t)pointer;
    return callback_stack_top != 0 && address > low && address < callback_stack_top &&
        bytes <= callback_stack_top - address;
}

void roundie_elf_set_firmware_version(const char *version)
{
    snprintf(firmware_version, sizeof(firmware_version), "%s", version != NULL ? version : "");
}

static bool core4_caller(uint32_t instance)
{
    return owner(instance) && status.abi_version == REP4_ABI;
}

static bool core4_output(const void *pointer, uint32_t bytes)
{
    return pointer != NULL && ((uintptr_t)pointer & 3U) == 0 &&
        (writable_range(pointer, bytes) || callback_stack(pointer, bytes));
}

/* An output struct: its first word is the caller's buffer size. */
static bool core4_struct_output(void *pointer)
{
    return core4_output(pointer, sizeof(uint32_t)) && core4_output(pointer, rep4_struct_size(pointer));
}

/* Section 8.4 LP1 passed, or the system withdrew permission to run. */
static bool core4_stopping(void)
{
    return !atomic_load(&allowed) || status.state == ROUNDIE_ELF_STOPPING ||
        status.state == ROUNDIE_ELF_UNLOADING || core4.phase == REP4_PHASE_STOPPING;
}

static int32_t core4_service_info(uint32_t instance, uint32_t service, rep_service_info_t *out)
{
    if (!core4_caller(instance) || !core4_struct_output(out)) {
        return REP_ERR_INVALID;
    }
    rep_service_info_t known;
    rep4_core_service_info(&core4, service, &known);
    status.api_calls++;
    return rep4_struct_write(out, sizeof(known), &known, sizeof(known));
}

static int32_t core4_service_get(uint32_t instance, uint32_t service, uint32_t major, uint32_t min_minor,
                                 const void **out_table)
{
    if (!core4_caller(instance) || !core4_output(out_table, sizeof(*out_table))) {
        return REP_ERR_INVALID;
    }
    const void *table = NULL;
    int32_t result = rep4_core_service_get(&core4, service, major, min_minor, &table);
    memcpy(out_table, &table, sizeof(table));
    status.api_calls++;
    return result;
}

static int32_t core4_limits(uint32_t instance, rep_limits_t *out)
{
    if (!core4_caller(instance) || !core4_struct_output(out)) {
        return REP_ERR_INVALID;
    }
    rep_limits_t known;
    rep4_core_limits(&core4, &known);
    status.api_calls++;
    return rep4_struct_write(out, sizeof(known), &known, sizeof(known));
}

static int32_t core4_system_info(uint32_t instance, rep_system_info_t *out)
{
    if (!core4_caller(instance) || !core4_struct_output(out)) {
        return REP_ERR_INVALID;
    }
    rep_system_info_t known;
    memset(&known, 0, sizeof(known));
    known.struct_size = sizeof(known);
    known.abi = REP4_ABI;
    known.flags = 0; /* no preference source yet (section 12.1) */
    snprintf(known.firmware_version, sizeof(known.firmware_version), "%s", firmware_version);
    snprintf(known.locale, sizeof(known.locale), "%s", "en");
    status.api_calls++;
    return rep4_struct_write(out, sizeof(known), &known, sizeof(known));
}

static int32_t core4_log(uint32_t instance, uint32_t level, const char *text, uint32_t length)
{
    if (!core4_caller(instance) || level > REP_LOG_DEBUG || length > REP_LOG_MAX_BYTES || text == NULL ||
        (length != 0 && !loaded_range(text, length, false) && !owned_range(text, length) &&
         !callback_stack(text, length))) {
        return REP_ERR_INVALID;
    }
    status.api_calls++;
    /* A full ring drops the line (counted, reported with the next one): the
     * call never waits for the console (section 11, "Blocking"). */
    (void)log_ring_put(&log_ring, instance, (uint8_t)level, text, length);
    roundie_elf_worker_wake();
    return REP_OK;
}

bool roundie_elf_log_poll(void)
{
    for (unsigned count = 0; count < ROUNDIE_ELF_LOG_POLL_LINES; count++) {
        log_ring_line_t line;
        uint32_t dropped = 0;
        bool taken = log_ring_take(&log_ring, &line, &dropped);
        if (dropped != 0) {
            ESP_LOGW("rep_app", "%" PRIu32 " log lines dropped: the log ring was full", dropped);
        }
        if (!taken) {
            return false;
        }
        int length = (int)line.length;
        if (line.level == REP_LOG_ERROR) {
            ESP_LOGE("rep_app", "instance=%" PRIu32 " %.*s", line.instance, length, line.text);
        } else if (line.level == REP_LOG_WARNING) {
            ESP_LOGW("rep_app", "instance=%" PRIu32 " %.*s", line.instance, length, line.text);
        } else if (line.level == REP_LOG_INFO) {
            ESP_LOGI("rep_app", "instance=%" PRIu32 " %.*s", line.instance, length, line.text);
        } else {
            ESP_LOGD("rep_app", "instance=%" PRIu32 " %.*s", line.instance, length, line.text);
        }
    }
    return true;
}

static int32_t core4_monotonic_us(uint32_t instance, uint64_t *out)
{
    if (!core4_caller(instance) || !core4_output(out, sizeof(*out))) {
        return REP_ERR_INVALID;
    }
    uint64_t now = (uint64_t)roundie_time_us();
    memcpy(out, &now, sizeof(now));
    status.api_calls++;
    return REP_OK;
}

static int32_t core4_alloc(uint32_t instance, uint32_t bytes, void **out)
{
    if (!core4_caller(instance) || !core4_output(out, sizeof(*out))) {
        return REP_ERR_INVALID;
    }
    void *pointer = NULL;
    memcpy(out, &pointer, sizeof(pointer));
    if (bytes == 0) {
        return REP_ERR_INVALID;
    }
    if (core4_stopping()) {
        return REP_ERR_STOPPING;
    }
    uint32_t quota = core4.limits.heap_quota_bytes;
    if (quota < CORE4_BLOCK_HEADER || bytes > quota - CORE4_BLOCK_HEADER ||
        bytes + CORE4_BLOCK_HEADER > quota - core4_heap_used) {
        return REP_ERR_LIMIT;
    }
    core4_block_t *block = roundie_elf_loader_alloc(CORE4_BLOCK_HEADER + bytes);
    if (block == NULL) {
        return REP_ERR_NO_MEMORY;
    }
    block->next = core4_blocks;
    block->bytes = bytes;
    block->instance = instance;
    core4_blocks = block;
    core4_heap_used += CORE4_BLOCK_HEADER + bytes;
    status.alloc_bytes += bytes;
    if (status.alloc_bytes > status.alloc_peak) {
        status.alloc_peak = status.alloc_bytes;
    }
    status.api_calls++;
    status.resources_acquired++;
    pointer = (uint8_t *)block + CORE4_BLOCK_HEADER;
    memcpy(out, &pointer, sizeof(pointer));
    return REP_OK;
}

/* Allowed while stopping (section 8.4): SDK allocations are freed at step 9. */
static int32_t core4_release(uint32_t instance, void *pointer)
{
    if (!core4_caller(instance) || pointer == NULL) {
        return REP_ERR_INVALID;
    }
    for (core4_block_t **link = &core4_blocks; *link != NULL; link = &(*link)->next) {
        core4_block_t *block = *link;
        if (block->instance == instance && (uint8_t *)block + CORE4_BLOCK_HEADER == (uint8_t *)pointer) {
            *link = block->next;
            core4_heap_used -= CORE4_BLOCK_HEADER + block->bytes;
            status.alloc_bytes -= block->bytes;
            roundie_elf_loader_free(block);
            status.api_calls++;
            status.resources_released++;
            return REP_OK;
        }
    }
    return REP_ERR_STALE;
}

static int32_t core4_timer_start(uint32_t instance, uint32_t period_us, uint32_t flags, rep_handle_t *out)
{
    if (!core4_caller(instance) || !core4_output(out, sizeof(*out))) {
        return REP_ERR_INVALID;
    }
    rep_handle_t handle = 0;
    int32_t result = REP_ERR_STOPPING;
    if (!core4_stopping()) {
        roundie_lock(&lock);
        result = rep4_core_timer_start(&core4, roundie_time_us(), period_us, flags, &handle);
        roundie_unlock(&lock);
    }
    memcpy(out, &handle, sizeof(handle));
    status.api_calls++;
    if (result == REP_OK) {
        status.resources_acquired++;
    }
    return result;
}

static int32_t core4_timer_set(uint32_t instance, rep_handle_t timer, uint32_t period_us, uint32_t flags)
{
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    int32_t result = REP_ERR_STOPPING;
    if (!core4_stopping()) {
        roundie_lock(&lock);
        result = rep4_core_timer_set(&core4, roundie_time_us(), timer, period_us, flags);
        roundie_unlock(&lock);
    }
    status.api_calls++;
    return result;
}

static int32_t core4_handle_close(uint32_t instance, rep_handle_t handle)
{
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    roundie_lock(&lock);
    uint32_t before = rep4_handles_count(&core4.handles, instance);
    int32_t result = rep4_core_handle_close(&core4, handle);
    uint32_t after = rep4_handles_count(&core4.handles, instance);
    roundie_unlock(&lock);
    if (after < before) {
        status.resources_released++;
    }
    core4_released();
    status.api_calls++;
    return result;
}

static int32_t core4_handle_status(uint32_t instance, rep_handle_t handle, rep_handle_status_t *out)
{
    if (!core4_caller(instance) || !core4_struct_output(out)) {
        return REP_ERR_INVALID;
    }
    rep_handle_status_t known;
    roundie_lock(&lock);
    int32_t result = rep4_core_handle_status(&core4, handle, &known);
    roundie_unlock(&lock);
    status.api_calls++;
    if (result != REP_OK) {
        return result;
    }
    return rep4_struct_write(out, sizeof(known), &known, sizeof(known));
}

bool roundie_elf_app_range(uint32_t instance, const void *pointer, uint32_t bytes, bool writable)
{
    if (!core4_caller(instance) || pointer == NULL || bytes == 0) {
        return false;
    }
    if (callback_stack(pointer, bytes)) {
        return true;
    }
    if (writable) {
        return writable_range(pointer, bytes);
    }
    return loaded_range(pointer, bytes, false) || owned_range(pointer, bytes);
}

bool roundie_elf_struct_output(uint32_t instance, void *pointer)
{
    return core4_caller(instance) && core4_struct_output(pointer);
}

int32_t roundie_elf_caller_check(uint32_t instance)
{
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    if (core4_stopping()) {
        return REP_ERR_STOPPING;
    }
    return REP_OK;
}

int32_t roundie_elf_sub_open(uint32_t instance, uint16_t service, uint16_t topic, rep_handle_t *out)
{
    *out = 0;
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    if (core4_stopping()) {
        return REP_ERR_STOPPING;
    }
    rep_handle_t opened = 0;
    roundie_lock(&lock);
    int32_t result = rep4_core_sub_open(&core4, service, topic, &opened);
    roundie_unlock(&lock);
    status.api_calls++;
    if (result == REP_OK) {
        status.resources_acquired++;
    }
    *out = opened;
    return result;
}

bool roundie_elf_sub_post_deferred(uint16_t service, uint16_t topic, const rep_event_v4_t *event)
{
    roundie_lock(&lock);
    uint32_t posted = rep4_core_sub_post(&core4, service, topic, event);
    roundie_unlock(&lock);
    return posted != 0;
}

void roundie_elf_sub_post(uint16_t service, uint16_t topic, const rep_event_v4_t *event)
{
    if (roundie_elf_sub_post_deferred(service, topic, event)) {
        roundie_elf_wake();
    }
}

bool roundie_elf_sub_post_handle_deferred(rep_handle_t handle, const rep_event_v4_t *event)
{
    roundie_lock(&lock);
    int32_t result = rep4_core_sub_post_handle(&core4, handle, event);
    roundie_unlock(&lock);
    return result == REP_OK;
}

void roundie_elf_sub_post_handle(rep_handle_t handle, const rep_event_v4_t *event)
{
    if (roundie_elf_sub_post_handle_deferred(handle, event)) {
        roundie_elf_wake();
    }
}

uint32_t roundie_elf_sub_count(uint16_t service, uint16_t topic)
{
    roundie_lock(&lock);
    uint32_t count = rep4_core_sub_count(&core4, service, topic);
    roundie_unlock(&lock);
    return count;
}

int32_t roundie_elf_op_submit(uint32_t instance, uint16_t service, uint32_t *handle, uint32_t *token)
{
    *handle = 0;
    *token = 0;
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    int32_t result = REP_ERR_STOPPING;
    if (!core4_stopping()) {
        rep_handle_t opened = 0;
        roundie_lock(&lock);
        result = rep4_core_op_submit(&core4, service, &opened, token);
        roundie_unlock(&lock);
        *handle = opened;
    }
    if (result == REP_OK) {
        status.resources_acquired++;
    }
    return result;
}

int32_t roundie_elf_op_submit_detached(uint32_t instance, uint16_t service, uint32_t *token)
{
    *token = 0;
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    /* Teardown callbacks only (section 8.4 steps 5 and 7): the runtime has
     * passed LP1 and is running on_stop or on_destroy of this instance. */
    int32_t result = REP_ERR_STOPPING;
    if (status.state == ROUNDIE_ELF_STOPPING || status.state == ROUNDIE_ELF_UNLOADING) {
        roundie_lock(&lock);
        result = rep4_core_op_submit_detached(&core4, service, token);
        roundie_unlock(&lock);
    }
    if (result == REP_OK) {
        status.detached_submitted++;
    }
    return result;
}

int32_t roundie_elf_op_cancel(uint32_t instance, uint16_t service, uint32_t handle)
{
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    roundie_lock(&lock);
    int32_t result = rep4_core_op_cancel(&core4, service, handle);
    roundie_unlock(&lock);
    return result;
}

int32_t roundie_elf_op_find(uint32_t instance, uint16_t service, uint32_t handle, uint32_t *token,
                            bool *finished)
{
    *token = 0;
    *finished = false;
    if (!core4_caller(instance)) {
        return REP_ERR_INVALID;
    }
    rep4_op_state_t found = REP4_OP_FREE;
    roundie_lock(&lock);
    int32_t result = rep4_core_op_find(&core4, service, handle, token, &found);
    roundie_unlock(&lock);
    *finished = found == REP4_OP_READY || found == REP4_OP_RETIRED;
    return result;
}

int32_t roundie_elf_op_begin(uint32_t token, bool *detached)
{
    roundie_lock(&lock);
    int32_t result = rep4_core_op_begin(&core4, token, detached);
    roundie_unlock(&lock);
    return result;
}

bool roundie_elf_op_should_stop(uint32_t token)
{
    roundie_lock(&lock);
    bool stop = rep4_core_op_should_stop(&core4, token);
    roundie_unlock(&lock);
    return stop;
}

int32_t roundie_elf_op_finish_deferred(uint32_t token, int32_t result, uint32_t revision, const void *payload,
                                       uint32_t length)
{
    int64_t now = roundie_time_us();
    roundie_lock(&lock);
    int32_t finished = rep4_core_op_finish(&core4, token, result, revision, payload, length, now);
    roundie_unlock(&lock);
    return finished;
}

int32_t roundie_elf_op_finish(uint32_t token, int32_t result, uint32_t revision, const void *payload,
                              uint32_t length)
{
    int32_t finished = roundie_elf_op_finish_deferred(token, result, revision, payload, length);
    if (finished == REP_OK) {
        roundie_elf_wake();
    }
    return finished;
}

bool roundie_elf_op_running(uint32_t token)
{
    roundie_lock(&lock);
    bool running = rep4_core_op_state(&core4, token) == REP4_OP_RUNNING;
    roundie_unlock(&lock);
    return running;
}

bool roundie_elf_hold_acquire(uint32_t instance)
{
    roundie_lock(&lock);
    bool admitted = instance != 0 && atomic_load(&allowed) && core4.instance == instance &&
        (core4.phase == REP4_PHASE_ACTIVE || core4.phase == REP4_PHASE_SUSPENDED) &&
        holds != UINT32_MAX;
    if (admitted) {
        holds++;
        holds_instance = instance;
    }
    roundie_unlock(&lock);
    return admitted;
}

void roundie_elf_hold_release(uint32_t instance)
{
    roundie_lock(&lock);
    bool last = false;
    if (holds != 0 && instance == holds_instance) {
        holds--;
        last = holds == 0;
    }
    roundie_unlock(&lock);
    if (last) {
        roundie_elf_wake(); /* a waiting or blocked unload continues */
    }
}

static const rep_core_v1_t core_v1 = {
    {REP_SVC_CORE, 1, 0, sizeof(rep_core_v1_t), 0},
    core4_service_info, core4_service_get, core4_limits, core4_system_info, core4_log,
    core4_monotonic_us, core4_alloc, core4_release, core4_timer_start, core4_handle_close,
    core4_handle_status, core4_timer_set,
};

/* Contracts this firmware implements for ABI 4 (section 3.3). Entries after
 * SERVICES4_FIXED are configured once at boot, before any application, by
 * the board-specific code (roundie_elf_power4_configure,
 * roundie_elf_display4_configure, roundie_elf_motion4_configure); until then
 * they are left out. */
#define SERVICES4_FIXED 2U
#define SERVICES4_MAX 17U /* one per catalog ID, 0x01..0x11 (section 12) */
static rep4_service_t services4[SERVICES4_MAX] = {
    {REP_SVC_CORE, 1, 0, REP_SVC_PRESENT, 0, 0, 0, {0, 0}, &core_v1},
    {REP_SVC_STORAGE, 1, 0, REP_SVC_PRESENT, 0, 0, 0, {0, 0}, &roundie_elf_storage4_table},
};
static const roundie_elf_service_ops_t storage4_ops = {NULL, NULL, NULL, roundie_elf_storage4_released, NULL};
/* services4_ops[i] belongs to services4[i]; written only before core4_ready. */
static const roundie_elf_service_ops_t *services4_ops[SERVICES4_MAX] = {NULL, &storage4_ops};
static uint32_t services4_count = SERVICES4_FIXED;

typedef enum {
    SERVICE_HOOK_STOP,
    SERVICE_HOOK_SUSPEND,
    SERVICE_HOOK_RESUME,
} service_hook_t;

/* Executor only, outside the lock: one lifecycle hook of every service, in
 * the order the services were added (manager_private.h). */
static void services4_hook(service_hook_t hook)
{
    for (uint32_t i = 0; i < services4_count; i++) {
        const roundie_elf_service_ops_t *ops = services4_ops[i];
        if (ops == NULL) {
            continue;
        }
        void (*call)(void) = NULL;
        if (hook == SERVICE_HOOK_STOP) {
            call = ops->on_stop;
        } else if (hook == SERVICE_HOOK_SUSPEND) {
            call = ops->on_suspend;
        } else {
            call = ops->on_resume;
        }
        if (call != NULL) {
            call();
        }
    }
}

/* Executor only, outside the lock: the instance ended (section 8.4 step 8). */
static void services4_ended(void)
{
    for (uint32_t i = 0; i < services4_count; i++) {
        const roundie_elf_service_ops_t *ops = services4_ops[i];
        if (ops != NULL && ops->ended != NULL) {
            ops->ended();
        }
    }
}

/* Executor only, outside the lock: lets services free retired results. */
static void core4_released(void)
{
    rep4_released_t released[REP4_OP_SLOTS];
    roundie_lock(&lock);
    uint32_t count = rep4_core_take_released(&core4, released, REP4_OP_SLOTS);
    roundie_unlock(&lock);
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t j = 0; j < services4_count; j++) {
            const roundie_elf_service_ops_t *ops = services4_ops[j];
            if (services4[j].service == released[i].service && ops != NULL && ops->released != NULL) {
                ops->released(released[i].token);
            }
        }
    }
}

bool roundie_elf_service_add(uint16_t service, uint16_t minor, uint32_t features, const void *table,
                             const roundie_elf_service_ops_t *ops)
{
    if (table == NULL || core4_ready || services4_count >= SERVICES4_MAX) {
        return false;
    }
    for (uint32_t i = 0; i < services4_count; i++) {
        if (services4[i].service == service) {
            return false;
        }
    }
    services4[services4_count] = (rep4_service_t){service, 1, minor, REP_SVC_PRESENT, 0, 0, 0,
                                                  {features, 0}, table};
    services4_ops[services4_count] = ops;
    services4_count++;
    return true;
}

bool roundie_elf_service_add_permitted(uint16_t service, uint16_t minor, uint32_t features, uint32_t permission,
                                       const void *table, const roundie_elf_service_ops_t *ops)
{
    if (!roundie_elf_service_add(service, minor, features, table, ops)) {
        return false;
    }
    services4[services4_count - 1U].permission = permission;
    return true;
}

/* Section 3.5: parses a .rep.abi record and checks its REQUIRED declarations
 * against this firmware's services. Reads only constant tables, so it may run
 * on any task. */
static bool manifest_supported(const void *bytes, size_t size, roundie_elf_manifest_t *manifest,
                               char error[ROUNDIE_ELF_ERROR_SIZE])
{
    if (!roundie_elf_manifest_parse(bytes, size, manifest, error)) {
        return false;
    }
    uint32_t failed = 0;
    int32_t checked = rep4_check_services(services4, services4_count, manifest, &failed);
    if (checked != REP_OK) {
        snprintf(error, ROUNDIE_ELF_ERROR_SIZE, "%s:0x%02" PRIx32,
                 checked == REP_ERR_DENIED ? "manifest-denied" : "manifest-unsupported", failed);
        return false;
    }
    return true;
}

bool roundie_elf_manifest_supported(const void *bytes, size_t size, char error[ROUNDIE_ELF_ERROR_SIZE])
{
    roundie_elf_manifest_t manifest;
    return manifest_supported(bytes, size, &manifest, error);
}

/* Once per boot. The seeds are not secret (section 7.1); they only keep
 * handle values from repeating the previous boot's in the common case. */
static void core4_boot(void)
{
    if (core4_ready) {
        return;
    }
    uint32_t seeds[REP4_HANDLE_SLOTS];
    uint64_t mix = (uint64_t)roundie_time_us() ^ (uint64_t)(uintptr_t)&core4;
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        mix += UINT64_C(0x9E3779B97F4A7C15);
        uint64_t value = mix;
        value = (value ^ (value >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
        value = (value ^ (value >> 27)) * UINT64_C(0x94D049BB133111EB);
        value = value ^ (value >> 31);
        seeds[i] = (uint32_t)value;
    }
    rep_limits_t limits;
    memset(&limits, 0, sizeof(limits));
    limits.timer_quota = CONFIG_ROUNDIE_REP4_TIMER_QUOTA;
    limits.timer_min_period_us = CONFIG_ROUNDIE_REP4_TIMER_MIN_PERIOD_US;
    limits.heap_quota_bytes = CONFIG_ROUNDIE_REP4_HEAP_QUOTA_BYTES;
    limits.callback_budget_us = CALLBACK_BUDGET_US;
    limits.alloc_alignment = CORE4_ALLOC_ALIGNMENT;
    rep4_core_init(&core4, services4, services4_count, seeds, &limits);
    core4_ready = true;
}

bool roundie_elf_storage_set(const void *data, size_t length)
{
    if (roundie_elf_busy() || storage.dirty || length > REP_STORAGE_CAPACITY ||
        (length != 0 && data == NULL)) {
        return false;
    }
    if (length != 0) {
        memcpy(storage.data, data, length);
    }
    storage.length = (uint32_t)length;
    storage.available = true; /* published by the next submission's prepare */
    return true;
}

void roundie_elf_storage_clear(void)
{
    if (!roundie_elf_busy()) {
        storage.available = false;
    }
}

bool roundie_elf_storage_take(void *data, size_t *length)
{
    if (roundie_elf_busy() || !storage.dirty) {
        return false;
    }
    memcpy(data, storage.data, storage.length);
    *length = storage.length;
    storage.dirty = false;
    storage.length = 0;
    return true;
}

static uintptr_t resolver(const char *name)
{
    /* The ABI table's row: ABI 4 binds nothing (docs/device-services.md 3.2). */
    if (!roundie_elf_import_matches(name, status.abi_version)) {
        ESP_LOGE("elf", "Rejected import: %s", name != NULL ? name : "(null)");
        return 0;
    }
    if (strcmp(name, "rep_abi_v1") == 0 && status.abi_version == 1) {
        return (uintptr_t)rep_abi_v1;
    }
    if (strcmp(name, "rep_abi_v2") == 0 && status.abi_version == 2) {
        return (uintptr_t)rep_abi_v2;
    }
    if (strcmp(name, "rep_storage_v1") == 0 && status.abi_version == 3) {
        return (uintptr_t)rep_storage_v1;
    }
    if (strcmp(name, "rep_audio_v1") == 0 && status.abi_version == 3) {
        return (uintptr_t)rep_audio_v1;
    }
    return strcmp(name, "rep_abi_v3") == 0 && status.abi_version == 3 ? (uintptr_t)rep_abi_v3 : 0;
}

static unsigned budget_bucket(uint32_t elapsed_us)
{
    if (elapsed_us < 1000U) {
        return 0;
    }
    if (elapsed_us < 10000U) {
        return 1;
    }
    if (elapsed_us < CALLBACK_NEAR_US) {
        return 2;
    }
    if (elapsed_us <= CALLBACK_BUDGET_US) {
        return 3;
    }
    return 4;
}

static void budget_callback(roundie_elf_budget_t *counters, uint32_t elapsed_us)
{
    counters->callbacks++;
    counters->buckets[budget_bucket(elapsed_us)]++;
    if (elapsed_us > counters->callback_max_us) {
        counters->callback_max_us = elapsed_us;
    }
}

static void budget_latency(roundie_elf_budget_t *counters, uint32_t latency_us)
{
    if (latency_us > counters->latency_max_us) {
        counters->latency_max_us = latency_us;
    }
}

/* Both latency call sites hold the lock; the instance histogram only. */
static void dispatch_latency(uint32_t latency_us)
{
#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
    if (dispatch != NULL) {
        roundie_dispatch_add(&dispatch->summary[ROUNDIE_DISPATCH_LATENCY], dispatch->bins[ROUNDIE_DISPATCH_LATENCY],
                             latency_us);
    }
#else
    (void)latency_us;
#endif
}

#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
/* Copied in short locked pieces: the lock disables interrupts. */
bool roundie_elf_dispatch_snapshot(roundie_dispatch_snapshot_t *out)
{
    const uint32_t piece = 64U;
    if (dispatch == NULL) {
        return false;
    }
    roundie_lock(&lock);
    out->instance = dispatch->instance;
    out->first_callback_us = dispatch->first_callback_us;
    memcpy(out->summary, dispatch->summary, sizeof(out->summary));
    roundie_unlock(&lock);
    for (uint32_t kind = 0; kind < ROUNDIE_DISPATCH_KINDS; kind++) {
        for (uint32_t first = 0; first < ROUNDIE_DISPATCH_BINS; first += piece) {
            roundie_lock(&lock);
            memcpy(&out->bins[kind][first], &dispatch->bins[kind][first], piece * sizeof(uint32_t));
            roundie_unlock(&lock);
        }
    }
    return true;
}
#endif

void roundie_elf_budget(roundie_elf_budget_t *instance, roundie_elf_budget_t *boot)
{
    roundie_lock(&lock);
    if (instance != NULL) {
        *instance = budget;
    }
    if (boot != NULL) {
        *boot = budget_boot;
    }
    roundie_unlock(&lock);
}

/* callback_active and the crash-record phase change together (M9.1). */
static void callback_state(bool active)
{
    callback_active = active;
    roundie_elf_loader_phase(active ? ROUNDIE_ELF_PHASE_CALLBACK : ROUNDIE_ELF_PHASE_IDLE);
}

static void callback_finished(int64_t started)
{
    uint32_t elapsed = (uint32_t)(roundie_time_us() - started);
    status.callbacks++;
    status.execute_us = elapsed;
    if (elapsed > status.callback_max_us) {
        status.callback_max_us = elapsed;
    }
    if (elapsed > CALLBACK_BUDGET_US) {
        status.over_budget = true;
        ESP_LOGW("elf", "Callback exceeded its %" PRIu32 " us budget: %" PRIu32 " us", CALLBACK_BUDGET_US, elapsed);
    }
    roundie_lock(&lock);
    budget_callback(&budget, elapsed);
    budget_callback(&budget_boot, elapsed);
#if CONFIG_ROUNDIE_DISPATCH_HISTOGRAM
    if (dispatch != NULL) {
        if (dispatch->summary[ROUNDIE_DISPATCH_CALLBACK].count == 0) {
            dispatch->first_callback_us = elapsed;
        }
        roundie_dispatch_add(&dispatch->summary[ROUNDIE_DISPATCH_CALLBACK], dispatch->bins[ROUNDIE_DISPATCH_CALLBACK],
                             elapsed);
    }
#endif
    roundie_unlock(&lock);
    callback_state(false);
}

static int32_t invoke(rep_callback_v2_t callback)
{
    rep_context_v2_t context = {status.abi_version, sizeof(context), status.instance, 0};
    int64_t started = roundie_time_us();
    callback_state(true);
    int32_t result = callback(&context);
    callback_finished(started);
    if (status.app_result == 0) {
        status.app_result = result;
    }
    return result;
}

static int32_t invoke4(rep_callback_v4_t callback)
{
    /* init, suspend, resume, stop and destroy are optional (NULL): an absent
     * callback is not called and counts as success (device-services §8.3). */
    if (callback == NULL) {
        return 0;
    }
    rep_context_v4_t context = {REP4_ABI, sizeof(context), status.instance, 0};
    int64_t started = roundie_time_us();
    callback_stack_top = (uintptr_t)__builtin_frame_address(0);
    callback_state(true);
    int32_t result = callback(&context);
    callback_finished(started);
    callback_stack_top = 0;
    if (status.app_result == 0) {
        status.app_result = result;
    }
    return result;
}

static void clear_events(void)
{
    roundie_lock(&lock);
    mailbox.admitting = false;
    budget.discarded += mailbox.count;
    budget_boot.discarded += mailbox.count;
    mailbox.released += mailbox.count;
    mailbox.count = 0;
    mailbox.head = 0;
    roundie_unlock(&lock);
}

static bool stop_lifecycle(void)
{
    if (!lifecycle_stopped) {
        int64_t started = roundie_time_us();
        clear_events();
        if (status.timer_handle != 0) {
            status.timer_handle = 0;
            timer_period_ms = 0;
            timer_due_us = 0;
            status.resources_reclaimed++;
        }
        if (status.subscriptions != 0) {
            status.subscriptions = 0;
            status.resources_released++;
        }
        state(ROUNDIE_ELF_STOPPING);
        if (status.abi_version == REP4_ABI) {
            /* Section 8.4 steps 1 and 3: handles closed and events cleared
             * before on_stop, which may still release and read state. */
            roundie_lock(&lock);
            uint32_t closed = rep4_core_stop(&core4);
            roundie_unlock(&lock);
            status.resources_reclaimed += closed;
            services4_hook(SERVICE_HOOK_STOP);
            core4_released();
        }
        if (ui_owned) {
            roundie_ui_close_admission(status.instance);
        }
        if (lifecycle_started) {
            int32_t stopped = status.abi_version == REP4_ABI ? invoke4(lifecycle4.stop) : invoke(lifecycle.stop);
            if (stopped != 0 && status.error[0] == '\0') {
                snprintf(status.error, sizeof(status.error), "callback-stop");
            }
        }
        release_audio(); /* after stop, so the app may close its own stream there */
        lifecycle_stopped = true;
        status.shutdown_us = (uint32_t)(roundie_time_us() - started);
    }
    if (ui_owned && !roundie_ui_transition(status.instance, ROUNDIE_UI_DESTROY)) {
        snprintf(status.error, sizeof(status.error), "ui-teardown-pending");
        state(ROUNDIE_ELF_STOPPING);
        return false;
    }
    state(ROUNDIE_ELF_STOPPED);
    return true;
}

/* Section 8.4 step 6, executor only: true once no hold is outstanding.
 * Waits up to T_ack, then quarantines (UNLOAD_BLOCKED) until the last release;
 * memory is never freed on the timeout. */
static bool acknowledged(void)
{
    roundie_lock(&lock);
    uint32_t outstanding = holds;
    roundie_unlock(&lock);
    status.holds = outstanding;
    if (outstanding == 0) {
        /* Measured from the first wait to the last release, quarantine
         * included (T_ack, docs/device-services.md F8). */
        uint32_t waited = 0;
        if (ack_started_us != 0) {
            int64_t elapsed = roundie_time_us() - ack_started_us;
            waited = elapsed > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
        }
        status.ack_wait_us = waited;
        if (waited > ack_wait_max_us) {
            ack_wait_max_us = waited;
        }
        status.ack_wait_max_us = ack_wait_max_us;
        ack_started_us = 0;
        ack_deadline_us = 0;
        if (strcmp(status.error, "ack-pending") == 0) {
            status.error[0] = '\0';
        }
        return true;
    }
    if (status.state == ROUNDIE_ELF_UNLOAD_BLOCKED) {
        return false;
    }
    int64_t now = roundie_time_us();
    if (ack_deadline_us == 0) {
        ack_started_us = now;
        ack_deadline_us = now + CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US;
    }
    if (now < ack_deadline_us) {
        if (status.error[0] == '\0') {
            snprintf(status.error, sizeof(status.error), "ack-pending");
        }
        state(ROUNDIE_ELF_UNLOADING);
        return false;
    }
    snprintf(status.error, sizeof(status.error), "unload-blocked");
    unload_blocked_total++;
    status.unload_blocked = unload_blocked_total;
    ESP_LOGE("elf", "Instance %" PRIu32 " unload blocked: %" PRIu32 " holds; memory quarantined",
             status.instance, outstanding);
    state(ROUNDIE_ELF_UNLOAD_BLOCKED);
    return false;
}

static void unload(void)
{
    /* A waiting or blocked unload resumes at step 6 without repeating the stop. */
    if (ack_deadline_us == 0) {
        clear_events();
        if (status.abi_version >= 2 && !stop_lifecycle()) {
            return;
        }
    }
    if (!acknowledged()) {
        return;
    }
    int64_t started = roundie_time_us();
    state(ROUNDIE_ELF_UNLOADING);
    if (lifecycle_initialized) {
        int32_t destroyed = status.abi_version == REP4_ABI ? invoke4(lifecycle4.destroy) : invoke(lifecycle.destroy);
        if (destroyed != 0 && status.error[0] == '\0') {
            snprintf(status.error, sizeof(status.error), "callback-destroy");
        }
    }
    lifecycle_initialized = false;
    if (status.abi_version == REP4_ABI && core4_ready) {
        roundie_lock(&lock);
        rep4_core_end(&core4); /* after on_destroy, the last application code */
        roundie_unlock(&lock);
        core4_released();
        services4_ended();
    }
    if (ui_owned) {
        if (!roundie_ui_retire(status.instance)) {
            snprintf(status.error, sizeof(status.error), "ui-retirement-pending");
            state(ROUNDIE_ELF_UNLOADING);
            return;
        }
        ui_owned = false;
    }
    lifecycle_started = false;
    memset(&lifecycle, 0, sizeof(lifecycle));
    memset(&lifecycle4, 0, sizeof(lifecycle4));
    for (unsigned i = 0; i < 4; i++) {
        if (allocations[i].pointer != NULL) {
            roundie_elf_loader_free(allocations[i].pointer);
            status.resources_reclaimed++;
        }
        allocations[i].pointer = NULL;
        allocations[i].bytes = 0;
        allocations[i].generation = 0;
    }
    status.resources_reclaimed += core4_free_blocks();
    status.alloc_bytes = 0;
    /* A dirty blob stays for the worker; no later instance reaches it. */
    storage.available = false;
    release_audio(); /* ABI 1 and 2 never open one; ABI 3 released it at stop */
    if (loader_initialized) {
        roundie_elf_loader_phase(ROUNDIE_ELF_PHASE_UNLOAD);
        roundie_elf_loader_unload();
        roundie_elf_loader_phase(ROUNDIE_ELF_PHASE_IDLE);
        loader_initialized = false;
        status.resources_released++;
    }
    /* Per-instance record and copied callback references retire after destroy. */
    status.resources_released += 2;
    status.after = memory();
    status.unload_us = (uint32_t)(roundie_time_us() - started);
    status.completed++;
    status.completed_us = roundie_time_us();
    state(ROUNDIE_ELF_UNLOADED);
}

esp_err_t roundie_elf_control(uint32_t instance, roundie_elf_control_t operation)
{
    roundie_lock(&lock);
    roundie_elf_state_t current = snapshot.state;
    bool valid = instance != 0 && instance == snapshot.instance && snapshot.abi_version >= 2 &&
        operation >= ROUNDIE_ELF_SUSPEND && operation <= ROUNDIE_ELF_UNLOAD &&
        mailbox.submitted != UINT32_MAX && mailbox.submitted == mailbox.completed;
    valid = valid && ((operation == ROUNDIE_ELF_SUSPEND && current == ROUNDIE_ELF_RUNNING) ||
        (operation == ROUNDIE_ELF_RESUME && current == ROUNDIE_ELF_SUSPENDED) ||
        ((operation == ROUNDIE_ELF_STOP || operation == ROUNDIE_ELF_UNLOAD) &&
         (current == ROUNDIE_ELF_RUNNING || current == ROUNDIE_ELF_SUSPENDED ||
          current == ROUNDIE_ELF_STOPPED || current == ROUNDIE_ELF_UNLOADED)));
    if (valid) {
        mailbox.control = operation;
        mailbox.submitted++;
        mailbox.admitting = false;
    }
    roundie_unlock(&lock);
    if (valid) {
        roundie_ui_close_admission(instance);
        roundie_elf_wake();
    }
    return valid ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* A single copied 32-bit payload. Generation is checked under the same lock as
 * admission; queue contents can only belong to the current loaded instance. */
/* coalesce: an undelivered VALUE event of the same widget takes the newer
 * payload in place; it keeps its queue position and original post time. */
static esp_err_t post_with_origin(uint32_t instance, uint32_t type, uint32_t value,
                                  uint32_t origin, bool coalesce, int64_t posted_us)
{
    esp_err_t result = ESP_OK;
    roundie_lock(&lock);
    if (!atomic_load(&allowed) || !mailbox.admitting || instance != snapshot.instance ||
        (snapshot.abi_version != 2 && snapshot.abi_version != 3) || snapshot.state != ROUNDIE_ELF_RUNNING) {
        mailbox.rejected++;
        budget.rejected++;
        budget_boot.rejected++;
        result = ESP_ERR_INVALID_STATE;
    } else {
        bool duplicate = false;
        for (uint32_t i = 0; i < mailbox.count; i++) {
            rep_event_v2_t *queued = &mailbox.events[(mailbox.head + i) % ROUNDIE_ELF_EVENT_CAPACITY];
            if (type == REP2_EVENT_TIMER && queued->type == type) {
                duplicate = true;
            }
            if (coalesce && type == REP3_EVENT_VALUE && queued->type == type && queued->value == value) {
                queued->reserved = origin;
                duplicate = true;
            }
            if (type == REP3_EVENT_CLOCK && queued->type == type) {
                /* The newest sample replaces the whole event, with its time. */
                queued->value = value;
                queued->reserved = origin;
                queued->posted_us = (uint64_t)posted_us;
                duplicate = true;
            }
        }
        if (duplicate) {
            mailbox.coalesced++;
            budget.coalesced++;
            budget_boot.coalesced++;
        } else if (mailbox.count == ROUNDIE_ELF_EVENT_CAPACITY) {
            mailbox.dropped++;
            budget.dropped++;
            budget_boot.dropped++;
            result = ESP_ERR_NO_MEM;
        } else {
            mailbox.events[(mailbox.head + mailbox.count) % ROUNDIE_ELF_EVENT_CAPACITY] =
                (rep_event_v2_t){type, sizeof(rep_event_v2_t), value, origin, (uint64_t)posted_us};
            mailbox.count++;
            mailbox.acquired++;
            if (mailbox.count > budget.queue_peak) {
                budget.queue_peak = mailbox.count;
            }
            if (mailbox.count > budget_boot.queue_peak) {
                budget_boot.queue_peak = mailbox.count;
            }
        }
    }
    roundie_unlock(&lock);
    if (result == ESP_OK) {
        roundie_elf_wake();
    }
    return result;
}

void roundie_elf_set_clock_source(roundie_elf_clock_source_t source)
{
    clock_source = source;
}

/* Posts local time at start, on each local minute and after a sync or zone
 * change. The source is sampled at most once per second, outside callbacks. */
static void clock_step(int64_t now_us)
{
    if (!clock_app || clock_source == NULL || now_us < clock_check_us) {
        return;
    }
    clock_check_us = now_us + 1000000;
    roundie_elf_clock_t clock;
    if (!clock_source(&clock)) {
        return;
    }
    bool due = !clock_sent || clock.revision != clock_revision || clock.monotonic_us >= clock_due_us;
    if (due && post_with_origin(status.instance, REP3_EVENT_CLOCK, clock.days, clock.ms_of_day,
                                false, clock.monotonic_us) == ESP_OK) {
        clock_sent = true;
        clock_revision = clock.revision;
        clock_due_us = clock.monotonic_us + (int64_t)(60000U - clock.ms_of_day % 60000U) * 1000;
    }
    if (clock_sent && clock_due_us < clock_check_us) {
        clock_check_us = clock_due_us;
    }
}

static esp_err_t post_event(uint32_t instance, uint32_t type, uint32_t value, int64_t posted_us)
{
    return post_with_origin(instance, type, value, 0, false, posted_us);
}

static bool ui_input(uint32_t instance, uint32_t type, uint32_t widget, uint32_t payload,
                     bool coalesce, int64_t posted_us)
{
    return post_with_origin(instance, type, widget, payload, coalesce, posted_us) == ESP_OK;
}

esp_err_t roundie_elf_post(uint32_t instance, uint32_t value)
{
    return post_event(instance, REP2_EVENT_USER, value, roundie_time_us());
}

/* Microseconds from now_us to due_us as a wait hint: SHORT once due. */
static uint32_t hint_until(int64_t due_us, int64_t now_us)
{
    if (due_us <= now_us) {
        return ROUNDIE_ELF_WAIT_SHORT_US;
    }
    int64_t remaining = due_us - now_us;
    if (remaining >= (int64_t)ROUNDIE_ELF_WAIT_NONE) {
        return ROUNDIE_ELF_WAIT_NONE - 1U;
    }
    return (uint32_t)remaining;
}

/* E5b: the wait hint after a step has done its work, from the instance's
 * state and its real deadlines (manager_private.h). Every source of work
 * without a deadline here wakes the executor itself: a post, a completion,
 * a hold release, a control request, admission, a submitted image, a UI
 * error (roundie_ui_set_error_wake). */
static uint32_t wait_hint(int64_t now_us)
{
    switch (status.state) {
    case ROUNDIE_ELF_STOPPING:
        /* ui-teardown-pending: the GUI task finishes the transition and
         * reports it to no one; checked again at the next tick. */
        return ROUNDIE_ELF_WAIT_IDLE_US;
    case ROUNDIE_ELF_UNLOADING:
        if (ack_deadline_us != 0) {
            /* T_ack: a release wakes the executor, the timeout does not. */
            return hint_until(ack_deadline_us, now_us);
        }
        return ROUNDIE_ELF_WAIT_IDLE_US; /* ui-retirement-pending, as above */
    case ROUNDIE_ELF_RUNNING:
        break;
    default:
        /* UNLOADED, READY, SUSPENDED, STOPPED, UNLOAD_BLOCKED (the last
         * release wakes): only a wake brings work. */
        return ROUNDIE_ELF_WAIT_NONE;
    }
    if (status.abi_version == REP4_ABI) {
        return ROUNDIE_ELF_WAIT_SHORT_US; /* step4() computes the exact hint */
    }
    if (status.abi_version < 2) {
        return ROUNDIE_ELF_WAIT_NONE;
    }
    roundie_lock(&lock);
    bool ready = mailbox.admitting && mailbox.count != 0;
    roundie_unlock(&lock);
    if (ready) {
        /* Events left after one delivery; their posts may have woken the
         * executor only once. */
        return ROUNDIE_ELF_WAIT_SHORT_US;
    }
    uint32_t hint = ROUNDIE_ELF_WAIT_NONE;
    if (status.timer_handle != 0) {
        hint = hint_until(timer_due_us, now_us);
    }
    if (clock_app && clock_source != NULL) {
        uint32_t clock = hint_until(clock_check_us, now_us);
        if (clock < hint) {
            hint = clock;
        }
    }
    return hint;
}

/* Section 9.4: ABI 4 events are delivered in batches. A batch ends when
 * nothing is ready, a control request or shutdown is pending, the instance
 * left RUNNING, or CONFIG_ROUNDIE_REP4_BATCH_US elapsed; the executor then
 * yields for at least one tick, so a steady event stream cannot starve tasks
 * of lower priority. Returns the wait hint of roundie_elf_step(). Admission
 * is linearized against control requests under the lock. */
static uint32_t step4(int64_t now_us)
{
    int64_t batch_started = now_us;
    for (;;) {
        rep_event_v4_t event;
        bool dispatch = false;
        roundie_lock(&lock);
        rep4_core_tick(&core4, now_us);
        bool interrupted = mailbox.control != 0 || mailbox.shutdown;
        if (mailbox.admitting && atomic_load(&allowed) && !interrupted) {
            dispatch = rep4_core_next(&core4, &event);
        }
        uint32_t until = rep4_core_until_due(&core4, now_us);
        roundie_unlock(&lock);
        if (interrupted) {
            return ROUNDIE_ELF_WAIT_SHORT_US; /* the request woke the executor already */
        }
        if (!dispatch) {
            /* E5b: the next core timer, or none: no tick polling. */
            if (until == UINT32_MAX) {
                return ROUNDIE_ELF_WAIT_NONE;
            }
            return until == 0 ? ROUNDIE_ELF_WAIT_SHORT_US : until;
        }
        rep_context_v4_t context = {REP4_ABI, sizeof(context), status.instance, 0};
        int64_t started = roundie_time_us();
        uint32_t latency = (uint32_t)((uint64_t)started - event.monotonic_us);
        if (latency > status.latency_max_us) {
            status.latency_max_us = latency;
        }
        roundie_lock(&lock);
        budget_latency(&budget, latency);
        budget_latency(&budget_boot, latency);
        dispatch_latency(latency);
        roundie_unlock(&lock);
        callback_stack_top = (uintptr_t)__builtin_frame_address(0);
        callback_state(true);
        ROUNDIE_TRACE_BEGIN(ROUNDIE_TRACE_CALLBACK);
        int32_t result = lifecycle4.on_event(&context, &event);
        ROUNDIE_TRACE_END(ROUNDIE_TRACE_CALLBACK);
        callback_finished(started);
        callback_stack_top = 0;
        status.events_delivered++;
        if (event.service == REP_SVC_CORE && event.kind == REP_CORE_EVENT_TIMER) {
            status.timers_delivered++;
        }
        if (result != 0) {
            status.app_result = result;
            snprintf(status.error, sizeof(status.error), "callback-event");
            unload();
            return wait_hint(roundie_time_us());
        }
        state(status.state);
        if (status.state != ROUNDIE_ELF_RUNNING) {
            return wait_hint(roundie_time_us());
        }
        now_us = roundie_time_us();
        if (now_us - batch_started >= CONFIG_ROUNDIE_REP4_BATCH_US) {
            status.batches_cut++;
            return 0;
        }
    }
}

uint32_t roundie_elf_step(int64_t now_us)
{
    if (executor == ROUNDIE_THREAD_NONE || roundie_thread_self() != executor || callback_active) {
        return ROUNDIE_ELF_WAIT_IDLE_US;
    }
    roundie_lock(&lock);
    bool shutdown = mailbox.shutdown || !atomic_load(&allowed);
    roundie_elf_control_t control = mailbox.control;
    mailbox.control = 0;
    uint32_t serial = mailbox.submitted;
    roundie_unlock(&lock);
    int32_t result = 0;
    roundie_ui_status_t ui;
    roundie_ui_status(&ui);
    if ((ui_owned && ui.error != 0) || status.state == ROUNDIE_ELF_STOPPING ||
        status.state == ROUNDIE_ELF_UNLOADING || status.state == ROUNDIE_ELF_UNLOAD_BLOCKED) {
        if (status.error[0] == '\0') {
            snprintf(status.error, sizeof(status.error), "ui-gui-failure");
        }
        unload();
        result = -1;
    } else if (shutdown && status.state != ROUNDIE_ELF_UNLOADED && status.state != ROUNDIE_ELF_LOADING) {
        unload();
        result = -1;
    } else if (control == ROUNDIE_ELF_UNLOAD && status.state != ROUNDIE_ELF_UNLOADED) {
        unload();
    } else if (control == ROUNDIE_ELF_STOP && status.state != ROUNDIE_ELF_UNLOADED) {
        stop_lifecycle();
    } else if (control == ROUNDIE_ELF_SUSPEND) {
        state(ROUNDIE_ELF_SUSPENDING);
        int64_t started = roundie_time_us();
        result = status.abi_version == REP4_ABI ? invoke4(lifecycle4.suspend) : invoke(lifecycle.suspend);
        status.suspend_us = (uint32_t)(roundie_time_us() - started);
        /* Already queued ordinary work is canceled, never replayed on resume. */
        clear_events();
        if (status.abi_version == REP4_ABI) {
            /* Leases and sessions end, sensors pause (section 11.2): their
             * completions wait like any. */
            services4_hook(SERVICE_HOOK_SUSPEND);
            /* Stream events are dropped; completions and state are held. */
            roundie_lock(&lock);
            rep4_core_suspend(&core4);
            roundie_unlock(&lock);
        }
        if (ui_owned && !roundie_ui_transition(status.instance, ROUNDIE_UI_HIDE)) {
            result = -1;
        }
        state(ROUNDIE_ELF_SUSPENDED);
    } else if (control == ROUNDIE_ELF_RESUME) {
        state(ROUNDIE_ELF_RESUMING);
        int64_t started = roundie_time_us();
        if (status.abi_version == REP4_ABI) {
            roundie_lock(&lock);
            rep4_core_resume(&core4, now_us);
            roundie_unlock(&lock);
            services4_hook(SERVICE_HOOK_RESUME);
            result = invoke4(lifecycle4.resume);
        } else {
            result = invoke(lifecycle.resume);
        }
        if (result == 0 && ui_owned && !roundie_ui_transition(status.instance, ROUNDIE_UI_SHOW)) {
            result = -1;
        }
        status.resume_us = (uint32_t)(roundie_time_us() - started);
        timer_due_us = now_us + (int64_t)timer_period_ms * 1000;
        state(ROUNDIE_ELF_RUNNING);
    }
    if (control != 0) {
        if ((result != 0 || status.error[0] != '\0') && status.state != ROUNDIE_ELF_UNLOADED) {
            if (status.error[0] == '\0') {
                snprintf(status.error, sizeof(status.error), "callback-control");
            }
            unload();
        }
        if (status.error[0] != '\0') {
            result = -1;
        }
        roundie_lock(&lock);
        mailbox.result = result;
        mailbox.completed = serial;
        mailbox.admitting = atomic_load(&allowed) && status.state == ROUNDIE_ELF_RUNNING;
        roundie_unlock(&lock);
        state(status.state);
        return wait_hint(roundie_time_us());
    }
    if (status.state != ROUNDIE_ELF_RUNNING || status.abi_version < 2 || shutdown) {
        return wait_hint(now_us);
    }
    if (status.abi_version == REP4_ABI) {
        return step4(now_us);
    }
    if (status.timer_handle != 0 && now_us >= timer_due_us) {
        post_event(status.instance, REP2_EVENT_TIMER, status.timer_handle, now_us);
        timer_due_us = now_us + (int64_t)timer_period_ms * 1000;
#if CONFIG_ROUNDIE_DEV_PACKAGES
        debug_tick(now_us);
#endif
    }
    clock_step(now_us);
    rep_event_v2_t event;
    bool dispatch = false;
    roundie_lock(&lock);
    /* Callback admission is linearized here against shutdown/control requests. */
    if (mailbox.admitting && atomic_load(&allowed) && mailbox.count != 0) {
        event = mailbox.events[mailbox.head];
        mailbox.head = (mailbox.head + 1) % ROUNDIE_ELF_EVENT_CAPACITY;
        mailbox.count--;
        mailbox.released++;
        dispatch = true;
    }
    roundie_unlock(&lock);
    if (dispatch) {
        bool ui_event = event.type == REP3_EVENT_BUTTON || event.type == REP3_EVENT_VALUE;
        if (ui_event && !roundie_ui_event_valid(status.instance, event.type, event.value, event.reserved)) {
            roundie_lock(&lock);
            mailbox.rejected++;
            budget.rejected++;
            budget_boot.rejected++;
            roundie_unlock(&lock);
            return wait_hint(now_us);
        }
#if CONFIG_ROUNDIE_DEV_PACKAGES
        uint32_t delay_ms = atomic_load(&debug_delivery_delay_ms);
        if (ui_event && delay_ms != 0) {
            /* Development diagnostic only (E0 §8.6): widens the window between
             * taking a UI event from the mailbox and on_event, so a STOP in
             * that window is reproducible. No lock is held while sleeping. */
            roundie_sleep_ms(delay_ms);
        }
#endif
        rep_context_v2_t context = {status.abi_version, sizeof(context), status.instance, 0};
        int64_t started = roundie_time_us();
        uint32_t latency = (uint32_t)((uint64_t)started - event.posted_us);
        if (latency > status.latency_max_us) {
            status.latency_max_us = latency;
        }
        roundie_lock(&lock);
        budget_latency(&budget, latency);
        budget_latency(&budget_boot, latency);
        dispatch_latency(latency);
        roundie_unlock(&lock);
        callback_state(true);
        result = lifecycle.on_event(&context, &event);
        callback_finished(started);
        status.events_delivered++;
        status.timers_delivered += event.type == REP2_EVENT_TIMER;
        status.users_delivered += event.type == REP2_EVENT_USER;
        if (ui_event) {
            roundie_ui_delivered(status.instance, latency);
            status.ui_delivered++;
        }
        if (event.type == REP2_EVENT_USER) {
            status.last_value = event.value;
        }
        if (result != 0) {
            status.app_result = result;
            snprintf(status.error, sizeof(status.error), "callback-event");
            unload();
        } else {
            state(status.state);
        }
    }
    return wait_hint(roundie_time_us());
}

bool roundie_elf_execute(const uint8_t *bytes, size_t size)
{
    if (executor == ROUNDIE_THREAD_NONE || roundie_thread_self() != executor ||
        status.state != ROUNDIE_ELF_LOADING || callback_active) {
        return false;
    }
    /* Only state() publishes the executor-owned work record to readers. */
    roundie_elf_info_t info;
    int64_t started = roundie_time_us();
    status.before = memory();
    loader_initialized = false;
    lifecycle_initialized = false;
    lifecycle_started = false;
    lifecycle_stopped = false;
    ui_owned = false;
    memset(&lifecycle, 0, sizeof(lifecycle));
    status.resources_acquired = 2; /* instance and callback-reference record */
    if (!atomic_load(&allowed)) {
        snprintf(status.error, sizeof(status.error), "system-policy");
        goto cleanup;
    }
    if (!roundie_elf_validate(bytes, size, &info, status.error)) {
        goto cleanup;
    }
    status.code_bytes = info.code_bytes;
    status.data_bytes = info.data_bytes;
    status.abi_version = info.abi_version;
    /* One start path per ABI; an ABI without one here is refused before
     * loading, never routed to another ABI's path. */
    switch (status.abi_version) {
    case 1:
    case 2:
    case 3:
        break;
    case REP4_ABI: {
        /* Launch check of the manifest's REQUIRED services (section 3.5);
         * package installation runs the same check. */
        if (!manifest_supported(bytes + info.manifest_offset, info.manifest_size, &manifest4, status.error)) {
            goto cleanup;
        }
        core4_boot();
        break;
    }
    default:
        snprintf(status.error, sizeof(status.error), "abi-runtime-unavailable");
        goto cleanup;
    }
    if (!roundie_elf_loader_reserve(&status.before, &info)) {
        snprintf(status.error, sizeof(status.error), "executable-memory-reserve");
        goto cleanup;
    }
    status.loader_result = roundie_elf_loader_init();
    if (status.loader_result != 0) {
        snprintf(status.error, sizeof(status.error), "loader-init");
        goto cleanup;
    }
    loader_initialized = true;
    status.resources_acquired++;
    roundie_elf_loader_phase(ROUNDIE_ELF_PHASE_LOAD);
    status.loader_result = roundie_elf_loader_relocate(bytes, size, resolver);
    roundie_elf_loader_phase(ROUNDIE_ELF_PHASE_IDLE);
    if (status.loader_result != 0) {
        snprintf(status.error, sizeof(status.error), "loader-relocation");
        goto cleanup;
    }
    status.relocated = memory();
    roundie_elf_loader_describe(status.instance, &info);
    status.load_us = (uint32_t)(roundie_time_us() - started);
    state(ROUNDIE_ELF_READY);
    if (!atomic_load(&allowed)) {
        snprintf(status.error, sizeof(status.error), "system-policy");
        goto cleanup;
    }
    started = roundie_time_us();
    if (status.abi_version == REP4_ABI) {
        typedef const rep_descriptor_v4_t *(*entry_v4_t)(const rep_core_v1_t *);
        entry_v4_t entry_v4;
        roundie_elf_entry_t loaded = roundie_elf_loader_entry();
        _Static_assert(sizeof(entry_v4) == sizeof(loaded), "Loader entry pointer");
        memcpy(&entry_v4, &loaded, sizeof(entry_v4));
        round_ui = false;
        clock_app = false;
        clock_sent = false;
        clock_check_us = 0;
        roundie_lock(&lock);
        rep4_core_begin(&core4, status.instance, &manifest4);
        roundie_unlock(&lock);
        roundie_elf_power4_begin(status.instance);
        callback_stack_top = (uintptr_t)__builtin_frame_address(0);
        callback_state(true);
        const rep_descriptor_v4_t *descriptor4 = entry_v4(&core_v1);
        callback_finished(started);
        callback_stack_top = 0;
        if (!descriptor4_valid(descriptor4)) {
            snprintf(status.error, sizeof(status.error), "application-descriptor");
            goto cleanup;
        }
        lifecycle4 = *descriptor4;
        /* start and on_event are required; the other callbacks may be NULL. */
        const rep_callback_v4_t optional4[] = {lifecycle4.init, lifecycle4.suspend, lifecycle4.resume,
            lifecycle4.stop, lifecycle4.destroy};
        if (!loaded_range((const void *)lifecycle4.start, 3, true)) {
            snprintf(status.error, sizeof(status.error), "application-callback");
            goto cleanup;
        }
        for (unsigned i = 0; i < sizeof(optional4) / sizeof(optional4[0]); i++) {
            if (optional4[i] != NULL && !loaded_range((const void *)optional4[i], 3, true)) {
                snprintf(status.error, sizeof(status.error), "application-callback");
                goto cleanup;
            }
        }
        if (!loaded_range((const void *)lifecycle4.on_event, 3, true) || !atomic_load(&allowed)) {
            snprintf(status.error, sizeof(status.error), "application-event-or-policy");
            goto cleanup;
        }
        /* Destroy is required even after a failed init to release partial state. */
        lifecycle_initialized = true;
        started = roundie_time_us();
        int32_t initialized = invoke4(lifecycle4.init);
        status.init_us = (uint32_t)(roundie_time_us() - started);
        if (initialized != 0) {
            snprintf(status.error, sizeof(status.error), "callback-init");
            goto cleanup;
        }
        state(ROUNDIE_ELF_INITIALIZED);
        if (!atomic_load(&allowed)) {
            snprintf(status.error, sizeof(status.error), "system-policy");
            goto cleanup;
        }
        state(ROUNDIE_ELF_STARTING);
        lifecycle_started = true; /* stop also cleans a partially failed start */
        if (invoke4(lifecycle4.start) != 0 || !atomic_load(&allowed)) {
            snprintf(status.error, sizeof(status.error), "callback-start-or-policy");
            goto cleanup;
        }
        status.executed = true;
        status.during = memory();
        state(ROUNDIE_ELF_RUNNING);
        roundie_lock(&lock);
        mailbox.admitting = atomic_load(&allowed) && !mailbox.shutdown && mailbox.control == 0;
        roundie_unlock(&lock);
        return true;
    }
    if (status.abi_version == 2 || status.abi_version == 3) {
        typedef const rep_descriptor_v2_t *(*entry_v2_t)(const rep_api_v2_t *);
        entry_v2_t entry_v2;
        roundie_elf_entry_t loaded = roundie_elf_loader_entry();
        _Static_assert(sizeof(entry_v2) == sizeof(loaded), "Loader entry pointer");
        memcpy(&entry_v2, &loaded, sizeof(entry_v2));
        callback_state(true);
        const rep_descriptor_v2_t *descriptor;
        /* For every ABI: an ABI 2 application must not inherit the previous
         * application's clock subscription, since it knows no clock event. */
        round_ui = false;
        clock_app = false;
        clock_sent = false;
        clock_check_us = 0;
        if (status.abi_version == 3) {
            ui_owned = roundie_ui_open(status.instance, ui_input);
            if (!ui_owned) {
                callback_state(false);
                snprintf(status.error, sizeof(status.error), "ui-owner-unavailable");
                goto cleanup;
            }
            typedef const rep_descriptor_v3_t *(*entry_v3_t)(const rep_api_v3_t *);
            entry_v3_t entry_v3;
            memcpy(&entry_v3, &loaded, sizeof(entry_v3));
            const rep_descriptor_v3_t *v3 = entry_v3(&api_v3);
            callback_finished(started);
            if (((uintptr_t)v3 & 3U) != 0 || !loaded_range(v3, sizeof(*v3), false) ||
                v3->abi_version != 3 || v3->struct_size != sizeof(*v3) ||
                (v3->required_capabilities & ~api_v3.capabilities) != 0 ||
                (v3->required_capabilities & REP3_CAP_UI) == 0) {
                snprintf(status.error, sizeof(status.error), "application-ui-descriptor");
                goto cleanup;
            }
            /* Same callback signatures, with explicit ABI 3 context version. */
            round_ui = (v3->required_capabilities & REP3_CAP_ROUND_UI) != 0;
            clock_app = (v3->required_capabilities & REP3_CAP_CLOCK) != 0;
            lifecycle = (rep_descriptor_v2_t){3, sizeof(*v3), v3->init, v3->start, v3->on_event,
                v3->suspend, v3->resume, v3->stop, v3->destroy};
            descriptor = &lifecycle;
        } else {
            descriptor = entry_v2(&api_v2);
            callback_finished(started);
        }
        if (status.abi_version == 2 && (((uintptr_t)descriptor & 3U) != 0 || !loaded_range(descriptor, sizeof(*descriptor), false) ||
            descriptor->abi_version != REP_ABI_V2 || descriptor->struct_size != sizeof(*descriptor))) {
            snprintf(status.error, sizeof(status.error), "application-descriptor");
            goto cleanup;
        }
        lifecycle = *descriptor;
        const rep_callback_v2_t callbacks[] = {lifecycle.init, lifecycle.start, lifecycle.suspend,
            lifecycle.resume, lifecycle.stop, lifecycle.destroy};
        for (unsigned i = 0; i < sizeof(callbacks) / sizeof(callbacks[0]); i++) {
            if (!loaded_range((const void *)callbacks[i], 3, true)) {
                snprintf(status.error, sizeof(status.error), "application-callback");
                goto cleanup;
            }
        }
        if (!loaded_range((const void *)lifecycle.on_event, 3, true) || !atomic_load(&allowed)) {
            snprintf(status.error, sizeof(status.error), "application-event-or-policy");
            goto cleanup;
        }
        /* Destroy is required even after a failed init to release partial state. */
        lifecycle_initialized = true;
        started = roundie_time_us();
        int32_t result = invoke(lifecycle.init);
        status.init_us = (uint32_t)(roundie_time_us() - started);
        if (result != 0) {
            snprintf(status.error, sizeof(status.error), "callback-init");
            goto cleanup;
        }
        state(ROUNDIE_ELF_INITIALIZED);
        if (!atomic_load(&allowed)) {
            snprintf(status.error, sizeof(status.error), "system-policy");
            goto cleanup;
        }
        state(ROUNDIE_ELF_STARTING);
        lifecycle_started = true; /* stop also cleans a partially failed start */
        if (invoke(lifecycle.start) != 0 || !atomic_load(&allowed)) {
            snprintf(status.error, sizeof(status.error), "callback-start-or-policy");
            goto cleanup;
        }
        if (ui_owned && !roundie_ui_transition(status.instance, ROUNDIE_UI_SHOW)) {
            snprintf(status.error, sizeof(status.error), "ui-start-barrier");
            goto cleanup;
        }
        status.executed = true;
        status.during = memory();
        status.subscriptions = 1;
        status.resources_acquired++;
        state(ROUNDIE_ELF_RUNNING);
        roundie_lock(&lock);
        mailbox.admitting = atomic_load(&allowed) && !mailbox.shutdown && mailbox.control == 0;
        roundie_unlock(&lock);
        return true;
    }
    typedef const rep_app_descriptor_t *(*entry_t)(const rep_api_t *);
    entry_t entry;
    roundie_elf_entry_t loaded = roundie_elf_loader_entry();
    _Static_assert(sizeof(entry) == sizeof(loaded), "Loader entry pointer representation");
    memcpy(&entry, &loaded, sizeof(entry));
    callback_state(true);
    const rep_app_descriptor_t *descriptor = entry(&api);
    callback_finished(started);
    if (((uintptr_t)descriptor & 3U) != 0 || !loaded_range(descriptor, sizeof(*descriptor), false) ||
        descriptor->abi_version != REP_ABI_VERSION || descriptor->struct_size != sizeof(*descriptor) ||
        !loaded_range((const void *)descriptor->on_start, 3, true)) {
        snprintf(status.error, sizeof(status.error), "application-descriptor");
        goto cleanup;
    }
    rep_app_context_t context = {REP_ABI_VERSION, sizeof(context), status.instance, REP_EVENT_START};
    if (!atomic_load(&allowed)) {
        snprintf(status.error, sizeof(status.error), "system-policy");
        goto cleanup;
    }
    state(ROUNDIE_ELF_RUNNING);
    status.during = memory();
    status.executed = true;
    started = roundie_time_us();
    callback_state(true);
    status.app_result = descriptor->on_start(&context);
    callback_finished(started);
cleanup:
    unload();
    return true;
}
