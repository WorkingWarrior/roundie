/* ABI 4 diagnostic application (EXPERIMENTAL; ABI 4 is not frozen).
 *
 * Built only from the public SDK (include/rep, sdk/cmake/Rep4App.cmake); it
 * uses no firmware, board, FreeRTOS, ESP-IDF or LVGL symbol, so one ELF serves
 * every Roundie board. It reports through core->log, one line per result:
 *
 *   DIAG <check> PASS|FAIL [values]      a checked, documented behaviour
 *   DIAG <topic> <values>                 a measurement or an observed value
 *   DIAG summary pass=N fail=M            after the last automatic phase
 *
 * Phases, in order, each started by a one-shot "step" timer that is re-armed
 * with timer_set (so the re-arm path runs on every phase change):
 *   start   discovery, system info, limits, allocations and the heap quota
 *   timing  a periodic timer at the minimum period: intervals and delivery
 *           latency
 *   oneshot a one-shot timer re-armed from its own callback ten times, then
 *           silent
 *   quota   timers up to the timer quota, stale handles
 *   storage write, read back, remove, cancel race, file quota (async, worker)
 *   flood   several timers at the minimum period with callbacks that use part
 *           of their budget: throughput, coalescing, drops
 *   reclaim allocations, timers and storage operations left open on purpose;
 *           the host then drives SUSPEND/RESUME/STOP/UNLOAD and compares the
 *           RESOURCES report with the one before START
 *
 * Saving at stop (section 8.3): on_stop writes a counter to saved.bin; the
 * write is accepted without a handle and runs after the instance ended. The
 * next start reads it back ("DIAG saved-previous") and the host compares it
 * with the value the previous instance reported ("DIAG stop-save").
 *
 * REP4_DIAG_FAULT selects a fault-injection build that skips the phases and
 * misbehaves once, 500 ms after start (device tests only, docs/rep4-diag.md):
 *   1 over-budget callback, 2 endless loop, 3 store to NULL, 4 stack overflow,
 *   5 start fails, 6 invalid arguments and forged handles (must be refused). */
#include "rep/rep4.h"
#include "rep/rep4_storage.h"

#ifndef REP4_DIAG_FAULT
#define REP4_DIAG_FAULT 0
#endif
/* Percent of the callback budget each flood callback spends busy; 0: none. */
#ifndef REP4_DIAG_FLOOD_PERCENT
#define REP4_DIAG_FLOOD_PERCENT 25
#endif

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_STORAGE, 1, 0));

/* ---- log lines -------------------------------------------------------- */

typedef struct {
    char text[REP_LOG_MAX_BYTES];
    uint32_t length;
} line_t;

static const rep_core_v1_t *core;
static uint32_t instance;
static uint32_t passed;
static uint32_t failed;

static void put(line_t *line, const char *text)
{
    while (*text != '\0' && line->length < sizeof(line->text)) {
        line->text[line->length] = *text;
        line->length++;
        text++;
    }
}

static void put_u64(line_t *line, uint64_t value)
{
    char digits[20];
    uint32_t count = 0;
    do {
        digits[count] = (char)('0' + (int)(value % 10U));
        count++;
        value /= 10U;
    } while (value != 0 && count < sizeof(digits));
    while (count > 0 && line->length < sizeof(line->text)) {
        count--;
        line->text[line->length] = digits[count];
        line->length++;
    }
}

static void put_i32(line_t *line, int32_t value)
{
    if (value < 0) {
        put(line, "-");
        put_u64(line, (uint64_t)(-(int64_t)value));
    } else {
        put_u64(line, (uint64_t)value);
    }
}

static void put_value(line_t *line, const char *name, uint64_t value)
{
    put(line, " ");
    put(line, name);
    put(line, "=");
    put_u64(line, value);
}

static void emit(line_t *line)
{
    (void)core->log(instance, REP_LOG_INFO, line->text, line->length);
    line->length = 0;
}

static void check(const char *name, int condition, int32_t detail)
{
    line_t line = {.length = 0};
    put(&line, "DIAG ");
    put(&line, name);
    if (condition) {
        passed++;
        put(&line, " PASS");
    } else {
        failed++;
        put(&line, " FAIL status=");
        put_i32(&line, detail);
    }
    emit(&line);
}

static uint64_t now_us(void)
{
    uint64_t now = 0;
    (void)core->monotonic_us(instance, &now);
    return now;
}

/* Spends `us` of the callback's budget without sleeping. A clock that does
 * not advance ends the wait instead of hanging the callback. */
static void busy_us(uint32_t us)
{
    uint64_t start = now_us();
    if (start == 0) {
        return;
    }
    uint64_t now = start;
    while (now - start < us) {
        now = now_us();
        if (now < start) {
            return;
        }
    }
}

/* ---- state -------------------------------------------------------------- */

enum {
    PHASE_TIMING,
    PHASE_ONESHOT,
    PHASE_QUOTA,
    PHASE_STORAGE,
    PHASE_FLOOD,
    PHASE_RECLAIM,
    PHASE_IDLE,
};

#define DIAG_TIMING_TICKS 100U
#define DIAG_ONESHOT_FIRES 10U
#define DIAG_ONESHOT_US 20000U
#define DIAG_STEP_US 20000U
#define DIAG_FLOOD_TIMERS 8U
#define DIAG_FLOOD_US 2000000U
#define DIAG_MAX_BLOCKS 64U
#define DIAG_MAX_TIMERS 64U
#define DIAG_QUOTA_FILES 40U
#define DIAG_DATA_BYTES REP_STORAGE_IO_MAX

static rep_limits_t limits;
static const rep_storage_service_v1_t *storage;
static rep_handle_t step;
static uint32_t phase;
static rep_handle_t saved_read;   /* the read of saved.bin from start */
static uint32_t saved_value;      /* what the previous instance saved; 0 if none */

static rep_handle_t timers[DIAG_MAX_TIMERS];
static uint32_t timer_count;

static struct {
    uint32_t ticks;
    uint32_t expirations;
    uint64_t last_us;
    uint64_t interval_min_us;
    uint64_t interval_max_us;
    uint64_t latency_max_us;
    uint32_t short_payloads; /* timer events without a full payload */
} timing;

static struct {
    uint32_t fires;
    uint32_t extra;
    uint32_t wrong;
} oneshot;

static struct {
    uint32_t events;
    uint32_t expirations;
    uint32_t coalesced;
    uint32_t dropped;
    uint64_t latency_max_us;
    uint64_t started_us;
    uint32_t begun;
    /* Per flood timer (index in timers[]): when timer_start was called, the
     * expirations delivered and the post time of the last delivery. */
    uint64_t start_before_us[DIAG_FLOOD_TIMERS];
    uint64_t start_after_us[DIAG_FLOOD_TIMERS];
    uint32_t delivered[DIAG_FLOOD_TIMERS];
    uint32_t deliveries[DIAG_FLOOD_TIMERS];
    uint64_t last_post_us[DIAG_FLOOD_TIMERS];
} flood;

static struct {
    uint32_t suspends;
    uint32_t resumes;
    uint32_t gaps;
    uint32_t events;
} lifecycle;

/* Storage phase: one operation at a time, driven by completions. */
enum {
    STORE_PREPARE, /* remove the files of an earlier run stopped midway */
    STORE_WRITE,
    STORE_READ,
    STORE_REMOVE,
    STORE_READ_ABSENT,
    STORE_CANCEL,
    STORE_QUOTA,
    STORE_CLEAN,
    STORE_DONE,
};
static struct {
    uint32_t step;
    rep_handle_t operation;
    uint64_t submitted_us;
    uint64_t latency_min_us;
    uint64_t latency_max_us;
    uint32_t latency_max_step;  /* STORE_* of the slowest operation */
    uint32_t latency_max_index; /* its position among all completions */
    uint32_t completions;
    uint32_t files;
    uint32_t removed;
    uint32_t clean_failed;
    uint32_t prepared;   /* names tried in STORE_PREPARE */
    uint32_t leftovers;  /* files found and removed there */
    uint32_t prepare_failed;
    rep_handle_t previous; /* the last completed operation */
    int32_t quota_status;
} store;

static uint32_t minimum_period(void)
{
    return limits.timer_min_period_us > 1000U ? limits.timer_min_period_us : 1000U;
}

/* Periods below the device's minimum are refused (REP_ERR_INVALID). */
static uint32_t at_least_minimum(uint32_t period_us)
{
    uint32_t minimum = minimum_period();
    return period_us > minimum ? period_us : minimum;
}

static void next_phase(void)
{
    phase++;
    int32_t status = core->timer_set(instance, step, at_least_minimum(DIAG_STEP_US), REP_TIMER_F_ONE_SHOT);
    if (status != REP_OK) {
        check("step-rearm", 0, status);
    }
}

/* ---- start: discovery, limits, allocations ------------------------------ */

static void discovery(void)
{
    line_t line = {.length = 0};
    for (uint32_t service = REP_SVC_CORE; service <= REP_SVC_MEDIA; service++) {
        rep_service_info_t info = {.struct_size = sizeof(info)};
        int32_t status = core->service_info(instance, service, &info);
        put(&line, "DIAG service");
        put_value(&line, "id", service);
        put(&line, " status=");
        put_i32(&line, status);
        put_value(&line, "state", info.state);
        put_value(&line, "major", info.major_max);
        put_value(&line, "minor", info.minor_of_max);
        put_value(&line, "permission", info.permission);
        put_value(&line, "features0", info.features[0]);
        emit(&line);
    }
    rep_service_info_t info = {.struct_size = sizeof(info)};
    int32_t status = core->service_info(instance, REP_SVC_CORE, &info);
    check("core-present", status == REP_OK && info.state == REP_SVC_PRESENT && info.major_max >= 1, status);
    info.struct_size = sizeof(info);
    status = core->service_info(instance, 0x7FFFU, &info);
    check("unknown-service-absent", status == REP_OK ? info.state == REP_SVC_ABSENT : status < 0, status);
    const void *table = NULL;
    status = core->service_get(instance, REP_SVC_CORE, 99, 0, &table);
    check("core-major-99-unsupported", status == REP_ERR_UNSUPPORTED, status);
    table = NULL;
    status = core->service_get(instance, REP_SVC_STORAGE, 1, 0, &table);
    storage = status == REP_OK ? table : NULL;
    put(&line, "DIAG storage-get status=");
    put_i32(&line, status);
    emit(&line);

    rep_system_info_t system = {.struct_size = sizeof(system)};
    status = core->system_info(instance, &system);
    check("system-info", status == REP_OK && system.abi == REP4_ABI, status);
    put(&line, "DIAG firmware ");
    system.firmware_version[sizeof(system.firmware_version) - 1] = '\0';
    put(&line, system.firmware_version);
    put(&line, " locale ");
    system.locale[sizeof(system.locale) - 1] = '\0';
    put(&line, system.locale);
    emit(&line);
}

static int32_t read_limits(void)
{
    limits.struct_size = sizeof(limits);
    int32_t status = core->limits(instance, &limits);
    check("limits", status == REP_OK && limits.timer_quota > 0 && limits.heap_quota_bytes > 0, status);
    line_t line = {.length = 0};
    put(&line, "DIAG limits");
    put_value(&line, "queue", limits.event_queue_capacity);
    put_value(&line, "operations", limits.max_operations);
    put_value(&line, "handles", limits.max_handles);
    put_value(&line, "budget_us", limits.callback_budget_us);
    put_value(&line, "timer_min_us", limits.timer_min_period_us);
    put_value(&line, "timers", limits.timer_quota);
    put_value(&line, "heap", limits.heap_quota_bytes);
    put_value(&line, "align", limits.alloc_alignment);
    emit(&line);
    return status;
}

static void allocations(void)
{
    static void *blocks[DIAG_MAX_BLOCKS];
    uint32_t alignment = limits.alloc_alignment == 0 ? 1U : limits.alloc_alignment;
    void *block = NULL;
    int32_t status = core->alloc(instance, 64, &block);
    check("alloc-aligned", status == REP_OK && block != NULL && (uintptr_t)block % alignment == 0, status);
    if (block != NULL) {
        uint8_t *bytes = block;
        for (uint32_t index = 0; index < 64; index++) {
            bytes[index] = (uint8_t)index;
        }
        status = core->release(instance, block);
        check("release", status == REP_OK, status);
        status = core->release(instance, block);
        check("release-twice-refused", status < 0, status);
    }

    /* The heap quota is enforced: blocks of 1/32 of it until refused. */
    uint32_t size = limits.heap_quota_bytes / 32U;
    if (size < 256U) {
        size = 256U;
    }
    uint32_t count = 0;
    uint64_t started = now_us();
    status = REP_OK;
    while (count < DIAG_MAX_BLOCKS) {
        status = core->alloc(instance, size, &blocks[count]);
        if (status != REP_OK) {
            break;
        }
        uint8_t *bytes = blocks[count];
        bytes[0] = 0xA5;
        bytes[size - 1U] = 0x5A;
        count++;
    }
    uint64_t took = now_us() - started;
    check("heap-quota-enforced",
          (status == REP_ERR_LIMIT || status == REP_ERR_NO_MEMORY) &&
          (uint64_t)count * size <= limits.heap_quota_bytes,
          status);
    line_t line = {.length = 0};
    put(&line, "DIAG heap");
    put_value(&line, "block", size);
    put_value(&line, "blocks", count);
    put_value(&line, "bytes", (uint64_t)count * size);
    put_value(&line, "alloc_us", took);
    emit(&line);
    int intact = 1;
    for (uint32_t index = 0; index < count; index++) {
        const uint8_t *bytes = blocks[index];
        if (bytes[0] != 0xA5 || bytes[size - 1U] != 0x5A) {
            intact = 0;
        }
        if (core->release(instance, blocks[index]) != REP_OK) {
            intact = 0;
        }
        blocks[index] = NULL;
    }
    check("heap-blocks-intact-and-released", intact, 0);
}

/* ---- phases ------------------------------------------------------------- */

static void close_timers(void)
{
    for (uint32_t index = 0; index < timer_count; index++) {
        (void)core->handle_close(instance, timers[index]);
        timers[index] = 0;
    }
    timer_count = 0;
}

static int32_t start_timer(uint32_t period_us, uint32_t flags)
{
    if (timer_count >= DIAG_MAX_TIMERS) {
        return REP_ERR_LIMIT;
    }
    int32_t status = core->timer_start(instance, period_us, flags, &timers[timer_count]);
    if (status == REP_OK) {
        timer_count++;
    }
    return status;
}


static void quota_phase(void)
{
    int32_t status = REP_OK;
    while (status == REP_OK) {
        status = start_timer(1000000U, 0);
    }
    /* The step timer counts against the same quota. */
    /* REP_ERR_LIMIT from start_timer's own cap would not test the runtime. */
    check("timer-quota-enforced",
          status == REP_ERR_LIMIT && timer_count < DIAG_MAX_TIMERS && timer_count + 1U == limits.timer_quota, status);
    rep_handle_t closed = timers[0];
    close_timers();
    /* docs/device-services.md section 7: closing again is idempotent, and
     * handle_status is the one call that accepts a tombstoned handle. */
    status = core->handle_close(instance, closed);
    check("closed-handle-close-idempotent", status == REP_OK, status);
    rep_handle_status_t handle = {.struct_size = sizeof(handle)};
    status = core->handle_status(instance, closed, &handle);
    check("closed-handle-tombstone", status == REP_OK && handle.state == REP_HANDLE_CLOSED, status);
    status = core->timer_set(instance, closed, minimum_period(), 0);
    check("closed-timer-set-stale", status == REP_ERR_STALE, status);
    next_phase();
}

static int32_t submit_storage(void)
{
    static const char quota_names[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcd";
    uint8_t data[DIAG_DATA_BYTES]; /* on the callback's stack: copied at the call */
    char name[8] = {'q', 'u', 'o', 't', 'a', '0', '\0', '\0'};
    int32_t status = REP_ERR_INVALID;
    store.operation = 0;
    store.submitted_us = now_us();
    switch (store.step) {
    case STORE_WRITE:
    case STORE_CANCEL:
    case STORE_QUOTA:
        for (uint32_t index = 0; index < sizeof(data); index++) {
            data[index] = (uint8_t)(index * 7U + store.step);
        }
        if (store.step == STORE_QUOTA) {
            name[5] = quota_names[store.files];
        }
        status = storage->write(instance, store.step == STORE_QUOTA ? name : "diag.bin", data, sizeof(data),
                                &store.operation);
        for (uint32_t index = 0; index < sizeof(data); index++) {
            data[index] = 0xEE; /* the system copied the data at the call */
        }
        if (status == REP_OK && store.step == STORE_CANCEL) {
            int32_t cancelled = storage->cancel(instance, store.operation);
            check("storage-cancel-accepted", cancelled == REP_OK, cancelled);
        }
        break;
    case STORE_READ:
    case STORE_READ_ABSENT:
        status = storage->read(instance, "diag.bin", 0, sizeof(data), &store.operation);
        break;
    case STORE_REMOVE:
        status = storage->remove(instance, "diag.bin", &store.operation);
        break;
    case STORE_PREPARE:
        /* Application files persist: every quota name, then diag.bin. */
        name[5] = quota_names[store.prepared];
        status = storage->remove(instance, store.prepared < DIAG_QUOTA_FILES ? name : "diag.bin",
                                 &store.operation);
        break;
    case STORE_CLEAN:
        /* The quota files, then diag.bin, left behind when the write won
         * the cancel race. */
        name[5] = quota_names[store.removed];
        status = storage->remove(instance, store.removed < store.files ? name : "diag.bin", &store.operation);
        break;
    default:
        break;
    }
    return status;
}

static void storage_phase_begin(void)
{
    if (storage == NULL) {
        line_t line = {.length = 0};
        put(&line, "DIAG storage SKIPPED (service not available)");
        emit(&line);
        next_phase();
        return;
    }
    store.step = STORE_PREPARE;
    store.latency_min_us = UINT64_MAX;
    int32_t status = submit_storage();
    check("storage-prepare-submitted", status == REP_OK, status);
    if (status != REP_OK) {
        next_phase();
    }
}

static void storage_done(void)
{
    line_t line = {.length = 0};
    put(&line, "DIAG storage");
    put_value(&line, "latency_min_us", store.latency_min_us);
    put_value(&line, "latency_max_us", store.latency_max_us);
    put_value(&line, "latency_max_step", store.latency_max_step);
    put_value(&line, "latency_max_index", store.latency_max_index);
    put_value(&line, "completions", store.completions);
    put_value(&line, "quota_files", store.files);
    put_value(&line, "leftovers", store.leftovers);
    emit(&line);
    check("storage-clean", store.clean_failed == 0, (int32_t)store.clean_failed);
    store.step = STORE_DONE;
    next_phase();
}

static void storage_completed(const rep_event_v4_t *event)
{
    if (event->handle != 0 && event->handle == store.previous) {
        /* Section 8.2: exactly one completion per operation. */
        check("storage-completion-once", 0, (int32_t)store.step);
        return;
    }
    if (event->handle != store.operation || store.step == STORE_DONE) {
        return;
    }
    store.previous = event->handle;
    uint64_t latency = now_us() - store.submitted_us;
    if (latency < store.latency_min_us) {
        store.latency_min_us = latency;
    }
    if (latency > store.latency_max_us) {
        store.latency_max_us = latency;
        store.latency_max_step = store.step;
        store.latency_max_index = store.completions;
    }
    store.completions++;
    rep_storage_completion_t completion = {0, 0};
    if (event->payload_length >= sizeof(completion)) {
        const uint8_t *from = event->data;
        uint8_t *to = (uint8_t *)&completion;
        for (uint32_t index = 0; index < sizeof(completion); index++) {
            to[index] = from[index];
        }
    }
    int32_t status = event->status;
    switch (store.step) {
    case STORE_PREPARE:
        if (status == REP_OK) {
            store.leftovers++;
        } else if (status != REP_ERR_UNAVAILABLE) {
            store.prepare_failed++;
        }
        store.prepared++;
        if (store.prepared > DIAG_QUOTA_FILES) {
            check("storage-prepare", store.prepare_failed == 0, (int32_t)store.prepare_failed);
            store.step = STORE_WRITE;
        }
        break;
    case STORE_WRITE:
        check("storage-write", status == REP_OK && completion.bytes == DIAG_DATA_BYTES, status);
        store.step = STORE_READ;
        break;
    case STORE_READ: {
        uint8_t data[DIAG_DATA_BYTES];
        uint32_t total = 0;
        int32_t copied = REP_OK;
        while (total < sizeof(data) && copied == REP_OK) {
            uint32_t length = 0;
            copied = storage->result(instance, event->handle, total, data + total, 1024U, &length);
            if (length == 0) {
                break;
            }
            total += length;
        }
        int same = status == REP_OK && copied == REP_OK && total == sizeof(data);
        for (uint32_t index = 0; same && index < sizeof(data); index++) {
            if (data[index] != (uint8_t)(index * 7U + STORE_WRITE)) {
                same = 0;
            }
        }
        check("storage-read-back", same, status != REP_OK ? status : copied);
        store.step = STORE_REMOVE;
        break;
    }
    case STORE_REMOVE:
        check("storage-remove", status == REP_OK, status);
        store.step = STORE_READ_ABSENT;
        break;
    case STORE_READ_ABSENT:
        check("storage-read-absent-unavailable", status == REP_ERR_UNAVAILABLE, status);
        store.step = STORE_CANCEL;
        break;
    case STORE_CANCEL:
        /* The race has two valid outcomes; exactly one completion arrives. */
        check("storage-cancel-one-outcome", status == REP_OK || status == REP_ERR_CANCELLED, status);
        store.step = STORE_QUOTA;
        break;
    case STORE_QUOTA:
        if (status == REP_OK && store.files + 1U < DIAG_QUOTA_FILES) {
            store.files++;
        } else {
            store.quota_status = status;
            check("storage-quota-enforced", status == REP_ERR_LIMIT, status);
            store.step = STORE_CLEAN;
        }
        break;
    case STORE_CLEAN:
        if (store.removed < store.files ? status != REP_OK : status != REP_OK && status != REP_ERR_UNAVAILABLE) {
            store.clean_failed++;
        }
        store.removed++;
        if (store.removed > store.files) {
            (void)core->handle_close(instance, event->handle);
            storage_done();
            return;
        }
        break;
    default:
        break;
    }
    (void)core->handle_close(instance, event->handle);
    status = submit_storage();
    if (status != REP_OK) {
        check("storage-submit", 0, status);
        storage_done();
    }
}

static void flood_begin(void)
{
    flood.begun = 1;
    flood.started_us = now_us();
    uint32_t wanted = limits.timer_quota > 1U ? limits.timer_quota - 1U : 0U;
    if (wanted > DIAG_FLOOD_TIMERS) {
        wanted = DIAG_FLOOD_TIMERS;
    }
    for (uint32_t index = 0; index < wanted; index++) {
        flood.start_before_us[index] = now_us();
        int32_t status = start_timer(minimum_period(), 0);
        flood.start_after_us[index] = now_us();
        if (status != REP_OK) {
            check("flood-timer", 0, status);
            break;
        }
    }
    (void)core->timer_set(instance, step, DIAG_FLOOD_US, REP_TIMER_F_ONE_SHOT);
}

static void flood_end(void)
{
    uint64_t took = now_us() - flood.started_us;
    /* A late executor coalesces ticks but counts every period (section 9):
     * a timer's delivered expirations are exactly the periods that ended by
     * the post time of its last delivery. Its start lies between the two
     * clock readings around timer_start, hence a range. Periods still
     * pending at the end are not delivered and not expected. */
    int32_t off = 0;
    uint32_t never = 0;
    /* Section 9.3 bounds how long a state record waits, it does not share
     * deliveries equally: a starved timer is one without a delivery in the
     * second half of the flood. */
    uint32_t starved = 0;
    uint32_t least = UINT32_MAX;
    for (uint32_t index = 0; index < timer_count; index++) {
        if (flood.last_post_us[index] < flood.started_us + took / 2U) {
            starved++;
        }
        if (flood.deliveries[index] < least) {
            least = flood.deliveries[index];
        }
    }
    line_t line = {.length = 0};
    put(&line, "DIAG flood");
    put_value(&line, "events", flood.events);
    put_value(&line, "expirations", flood.expirations);
    put_value(&line, "coalesced", flood.coalesced);
    put_value(&line, "dropped", flood.dropped);
    put_value(&line, "latency_max_us", flood.latency_max_us);
    put_value(&line, "events_per_s", took == 0 ? 0 : (uint64_t)flood.events * 1000000U / took);
    put_value(&line, "timers", timer_count);
    put_value(&line, "least_deliveries", least);
    put_value(&line, "took_us", took);
    emit(&line);
    for (uint32_t index = 0; index < timer_count; index++) {
        if (flood.delivered[index] == 0) {
            never++;
            continue;
        }
        uint64_t last = flood.last_post_us[index];
        uint64_t fewest = last > flood.start_after_us[index] ?
                          (last - flood.start_after_us[index]) / minimum_period() : 0;
        uint64_t most = last > flood.start_before_us[index] ?
                        (last - flood.start_before_us[index]) / minimum_period() : 0;
        if (flood.delivered[index] < fewest) {
            off -= (int32_t)(fewest - flood.delivered[index]);
        } else if (flood.delivered[index] > most) {
            off += (int32_t)(flood.delivered[index] - most);
        }
    }
    close_timers();
    check("flood-delivered", flood.events > 0 && flood.expirations >= flood.events && never == 0, (int32_t)never);
    check("flood-every-period-counted", off == 0, off);
    check("flood-no-starvation", starved == 0, (int32_t)starved);
    next_phase();
}

static void reclaim_begin(void)
{
    static void *kept[4];
    int ok = 1;
    /* A quarter of the quota in all, leaving room for allocator overhead. */
    uint32_t size = limits.heap_quota_bytes / 16U;
    for (uint32_t index = 0; index < 4; index++) {
        if (core->alloc(instance, size, &kept[index]) != REP_OK) {
            ok = 0;
        }
    }
    for (uint32_t index = 0; index < 3; index++) {
        if (start_timer(100000U, 0) != REP_OK) {
            ok = 0;
        }
    }
    if (storage != NULL) {
        uint8_t data[512];
        for (uint32_t index = 0; index < sizeof(data); index++) {
            data[index] = (uint8_t)index;
        }
        rep_handle_t operation = 0;
        if (storage->write(instance, "reclaim.bin", data, sizeof(data), &operation) != REP_OK) {
            ok = 0;
        }
    }
    check("reclaim-armed", ok, 0);
    line_t line = {.length = 0};
    put(&line, "DIAG summary");
    put_value(&line, "pass", passed);
    put_value(&line, "fail", failed);
    emit(&line);
    put(&line, "DIAG ready: drive SUSPEND/RESUME/STOP/UNLOAD from the host");
    emit(&line);
    phase = PHASE_IDLE;
}

static void step_fired(void)
{
    switch (phase) {
    case PHASE_TIMING:
        timing.interval_min_us = UINT64_MAX;
        if (start_timer(minimum_period(), 0) != REP_OK) {
            check("timing-timer", 0, REP_ERR_LIMIT);
            next_phase();
        }
        break;
    case PHASE_ONESHOT:
        if (oneshot.fires == 0) {
            int32_t status = start_timer(at_least_minimum(DIAG_ONESHOT_US), REP_TIMER_F_ONE_SHOT);
            if (status != REP_OK) {
                check("oneshot-timer", 0, status);
                next_phase();
            }
        } else {
            check("oneshot-rearmed-in-place", oneshot.fires == DIAG_ONESHOT_FIRES && oneshot.wrong == 0, 0);
            check("oneshot-silent-after-last", oneshot.extra == 0, (int32_t)oneshot.extra);
            close_timers();
            next_phase();
        }
        break;
    case PHASE_QUOTA:
        quota_phase();
        break;
    case PHASE_STORAGE:
        storage_phase_begin();
        break;
    case PHASE_FLOOD:
        if (!flood.begun) {
            flood_begin();
        } else {
            flood_end();
        }
        break;
    case PHASE_RECLAIM:
        reclaim_begin();
        break;
    default:
        break;
    }
}

static void timer_fired(const rep_event_v4_t *event, uint64_t latency)
{
    rep_core_timer_event_t payload = {1, 0};
    if (event->payload_length < sizeof(payload)) {
        timing.short_payloads++;
    } else {
        const uint8_t *from = event->data;
        uint8_t *to = (uint8_t *)&payload;
        for (uint32_t index = 0; index < sizeof(payload); index++) {
            to[index] = from[index];
        }
    }
    switch (phase) {
    case PHASE_TIMING:
        timing.ticks++;
        timing.expirations += payload.expirations;
        if (latency > timing.latency_max_us) {
            timing.latency_max_us = latency;
        }
        if (timing.last_us != 0) {
            uint64_t interval = event->monotonic_us - timing.last_us;
            if (interval < timing.interval_min_us) {
                timing.interval_min_us = interval;
            }
            if (interval > timing.interval_max_us) {
                timing.interval_max_us = interval;
            }
        }
        timing.last_us = event->monotonic_us;
        if (timing.ticks == DIAG_TIMING_TICKS) {
            close_timers();
            line_t line = {.length = 0};
            put(&line, "DIAG timing");
            put_value(&line, "period_us", minimum_period());
            put_value(&line, "interval_min_us", timing.interval_min_us);
            put_value(&line, "interval_max_us", timing.interval_max_us);
            put_value(&line, "latency_max_us", timing.latency_max_us);
            put_value(&line, "expirations", timing.expirations);
            emit(&line);
            check("timing-payload", timing.short_payloads == 0, (int32_t)timing.short_payloads);
            check("timing-ticks", timing.expirations >= timing.ticks, 0);
            /* Expiration times are periods apart: none early, none doubled. */
            check("timing-interval", timing.interval_min_us >= minimum_period() * 3U / 4U,
                  (int32_t)timing.interval_min_us);
            next_phase();
        }
        break;
    case PHASE_ONESHOT:
        if (oneshot.fires >= DIAG_ONESHOT_FIRES) {
            oneshot.extra++;
            break;
        }
        oneshot.fires++;
        if (payload.expirations != 1U || event->handle != timers[0]) {
            oneshot.wrong++;
        }
        if (oneshot.fires < DIAG_ONESHOT_FIRES) {
            int32_t status = core->timer_set(instance, timers[0], at_least_minimum(DIAG_ONESHOT_US), REP_TIMER_F_ONE_SHOT);
            if (status != REP_OK) {
                oneshot.wrong++;
            }
        } else {
            /* Five periods after the last fire: a one-shot stays silent. */
            (void)core->timer_set(instance, step, 5U * at_least_minimum(DIAG_ONESHOT_US), REP_TIMER_F_ONE_SHOT);
        }
        break;
    case PHASE_FLOOD:
        flood.events++;
        flood.expirations += payload.expirations;
        for (uint32_t index = 0; index < timer_count && index < DIAG_FLOOD_TIMERS; index++) {
            if (timers[index] == event->handle) {
                flood.delivered[index] += payload.expirations;
                flood.deliveries[index]++;
                flood.last_post_us[index] = event->monotonic_us;
            }
        }
        if ((event->flags & REP_EVENT_F_COALESCED) != 0 || payload.expirations > 1U) {
            flood.coalesced++;
        }
        if ((event->flags & REP_EVENT_F_DROPPED) != 0) {
            flood.dropped += event->dropped;
        }
        if (latency > flood.latency_max_us) {
            flood.latency_max_us = latency;
        }
        busy_us((uint32_t)((uint64_t)limits.callback_budget_us * REP4_DIAG_FLOOD_PERCENT / 100U));
        break;
    default:
        break;
    }
}

/* ---- fault injection ---------------------------------------------------- */

#if REP4_DIAG_FAULT == 4
static volatile uint32_t recursion_floor = 1; /* never 0: the recursion has no end */
static uint32_t recurse(volatile uint8_t *previous)
{
    volatile uint8_t frame[256];
    frame[0] = previous == 0 ? 1 : (uint8_t)(previous[0] + 1U);
    if (recursion_floor == 0) {
        return frame[0];
    }
    return recurse(frame) + frame[0];
}
#endif

static void inject_fault(void)
{
    line_t line = {.length = 0};
    put(&line, "DIAG fault ");
    put_u64(&line, REP4_DIAG_FAULT);
    put(&line, " now");
    emit(&line);
#if REP4_DIAG_FAULT == 1
    busy_us(limits.callback_budget_us * 3U);
#elif REP4_DIAG_FAULT == 2
    volatile uint32_t spin = 0;
    for (;;) {
        spin++;
    }
#elif REP4_DIAG_FAULT == 3
    *(volatile uint32_t *)0 = 1;
#elif REP4_DIAG_FAULT == 4
    (void)recurse(0);
#elif REP4_DIAG_FAULT == 6
    void *block = NULL;
    rep_handle_t handle = 0;
    check("forged-handle-close", core->handle_close(instance, 0x12345678U) < 0, 0);
    check("zero-handle-close", core->handle_close(instance, 0) < 0, 0);
    check("foreign-instance", core->timer_start(instance + 1U, 1000000U, 0, &handle) == REP_ERR_INVALID, 0);
    check("timer-below-minimum", core->timer_start(instance, 1, 0, &handle) == REP_ERR_INVALID, 0);
    check("timer-unknown-flag", core->timer_start(instance, 1000000U, 0x80U, &handle) == REP_ERR_INVALID, 0);
    check("release-foreign-pointer", core->release(instance, (void *)&line) < 0, 0);
    check("alloc-over-quota", core->alloc(instance, limits.heap_quota_bytes + 1U, &block) < 0, 0);
    check("log-unknown-level", core->log(instance, 99, "x", 1) == REP_ERR_INVALID, 0);
    if (storage != NULL) {
        rep_handle_t operation = 0;
        check("storage-bad-name", storage->read(instance, "../x", 0, 1, &operation) == REP_ERR_INVALID, 0);
        check("storage-oversize", storage->read(instance, "x", 0, REP_STORAGE_IO_MAX + 1U, &operation) ==
              REP_ERR_INVALID, 0);
        uint32_t length = 0;
        check("storage-result-forged", storage->result(instance, 0x12345678U, 0, &line, 1, &length) < 0, 0);
    }
    put(&line, "DIAG summary");
    put_value(&line, "pass", passed);
    put_value(&line, "fail", failed);
    emit(&line);
#endif
}

/* ---- callbacks ---------------------------------------------------------- */

static int32_t init(const rep_context_v4_t *context)
{
    if (context->abi != REP4_ABI || context->struct_size < sizeof(*context)) {
        return REP_ERR_INVALID;
    }
    instance = context->instance;
    line_t line = {.length = 0};
    put(&line, "DIAG init fault=");
    put_u64(&line, REP4_DIAG_FAULT);
    emit(&line);
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    int32_t status = read_limits();
    if (status != REP_OK) {
        return status;
    }
#if REP4_DIAG_FAULT == 5
    return REP_ERR_INVALID;
#endif
    if (!REP_HAS_T(rep_core_v1_t, core, timer_set)) {
        check("core-timer-set", 0, REP_ERR_UNSUPPORTED);
        return REP_ERR_UNSUPPORTED;
    }
    discovery();
    if (REP4_DIAG_FAULT != 0) {
        return core->timer_start(instance, 500000U, REP_TIMER_F_ONE_SHOT, &step);
    }
    allocations();
    saved_value = 0;
    saved_read = 0;
    if (storage != NULL) {
        int32_t read = storage->read(instance, "saved.bin", 0, sizeof(saved_value), &saved_read);
        check("saved-read-submitted", read == REP_OK, read);
    }
    phase = PHASE_TIMING;
    return core->timer_start(instance, at_least_minimum(DIAG_STEP_US), REP_TIMER_F_ONE_SHOT, &step);
}

/* saved.bin from the previous instance: absent on the first run. */
static void saved_completed(const rep_event_v4_t *event)
{
    uint32_t value = 0;
    uint32_t length = 0;
    int32_t status = event->status;
    if (status == REP_OK) {
        status = storage->result(instance, event->handle, 0, &value, sizeof(value), &length);
        if (status == REP_OK && length != sizeof(value)) {
            status = REP_ERR_IO;
        }
    }
    if (status == REP_OK) {
        saved_value = value;
    }
    (void)core->handle_close(instance, event->handle);
    saved_read = 0;
    line_t line = {.length = 0};
    put(&line, "DIAG saved-previous status=");
    put_i32(&line, status);
    put_value(&line, "value", value);
    emit(&line);
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    instance = context->instance;
    uint64_t now = now_us();
    uint64_t latency = now > event->monotonic_us ? now - event->monotonic_us : 0;
    lifecycle.events++;
    if ((event->flags & REP_EVENT_F_GAP) != 0) {
        lifecycle.gaps++;
    }
    if (event->service == REP_SVC_CORE && event->kind == REP_CORE_EVENT_TIMER) {
        if (event->handle == step) {
            if (REP4_DIAG_FAULT == 0) {
                step_fired();
            } else {
                inject_fault();
            }
        } else {
            timer_fired(event, latency);
        }
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED) {
        if (event->handle == saved_read && saved_read != 0) {
            saved_completed(event);
        } else if (phase == PHASE_STORAGE) {
            storage_completed(event);
        }
        /* Later completions (the reclaim write) stay open: STOP must reclaim them. */
    }
    return REP_OK;
}

static void lifecycle_line(const char *what)
{
    line_t line = {.length = 0};
    put(&line, "DIAG ");
    put(&line, what);
    put_value(&line, "suspends", lifecycle.suspends);
    put_value(&line, "resumes", lifecycle.resumes);
    put_value(&line, "events", lifecycle.events);
    put_value(&line, "gaps", lifecycle.gaps);
    emit(&line);
}

static int32_t suspend(const rep_context_v4_t *context)
{
    instance = context->instance;
    lifecycle.suspends++;
    lifecycle_line("suspend");
    return REP_OK;
}

static int32_t resume(const rep_context_v4_t *context)
{
    instance = context->instance;
    lifecycle.resumes++;
    lifecycle_line("resume");
    return REP_OK;
}

/* Leaves allocations, timers and operations open on purpose: the system must
 * reclaim them (docs/device-services.md section 8.4). Saves a counter with a
 * write that can no longer report back (section 8.3). */
static int32_t stop(const rep_context_v4_t *context)
{
    instance = context->instance;
    lifecycle_line("stop");
    if (storage != NULL && REP4_DIAG_FAULT == 0) {
        uint32_t value = saved_value + 1U;
        rep_handle_t operation = 1;
        int32_t status = storage->write(instance, "saved.bin", &value, sizeof(value), &operation);
        line_t line = {.length = 0};
        put(&line, "DIAG stop-save status=");
        put_i32(&line, status);
        put_value(&line, "handle", operation);
        put_value(&line, "value", value);
        emit(&line);
    }
    return REP_OK;
}

static int32_t destroy(const rep_context_v4_t *context)
{
    (void)context;
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    REP4_ABI, sizeof(rep_descriptor_v4_t), init, start, on_event, suspend, resume, stop, destroy,
};

__attribute__((visibility("default")))
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    if (table == NULL || table->header.service != REP_SVC_CORE || table->header.major != 1 ||
        table->header.struct_size < sizeof(rep_table_header_t)) {
        return NULL;
    }
    core = table;
    return &descriptor;
}
