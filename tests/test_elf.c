#include <assert.h>
#include <dirent.h>
#include <elf.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "rep/rep_app.h"
/* Compile actual manager, including private ownership checks, with a mocked
 * IDF/loader backend. No Xtensa code is executed on the host. */
#include "../components/roundie_elf/manager.c"
#include "roundie_elf_motion.h"
#include "roundie_elf_audio.h"
#include "../components/roundie_elf/audio4_state.h"
#include "../components/roundie_elf/audio_in4_state.h"
#include "roundie_stream.h"
#include "../components/roundie_elf/rep4_core.c"
#include "../components/roundie_elf/rep4_events.c"
#include "../components/roundie_elf/rep4_handles.c"
#include "../components/roundie_elf/rep4_struct.c"
#include "../components/roundie_elf/log_ring.c"
#include "../components/roundie_elf/executor.c"
#include "../components/roundie_elf/idf/loader.c"
#include "../components/roundie_elf/crash.c"

/* rep_audio_v1 backend: roundie_audio's stream calls, mocked. The ring takes
 * up to ROUNDIE_AUDIO_RING_BYTES; tests empty it as playback would. */
static struct {
    bool ready;
    uint32_t next;
    uint32_t handle;
    uint32_t owner;
    uint32_t rate;
    uint8_t channels;
    uint32_t buffered;
    uint32_t total;
    int32_t peak;
    uint32_t opens;
    uint32_t closes;
    uint32_t drained;
    uint32_t releases;
    const roundie_audio_client_t *client; /* ABI 4 session (audio4.c) */
    uint32_t context;
    uint32_t ends;
    uint32_t last_reason;
    bool busy; /* a system sound holds the speaker */
} mock_audio = {.ready = true};
/* The audio task's end of a client stream: once, with no lock held. */
static void mock_audio_ended(uint32_t reason)
{
    const roundie_audio_client_t *client = mock_audio.client;
    uint32_t context = mock_audio.context;
    mock_audio.handle = 0;
    mock_audio.client = NULL;
    mock_audio.ends++;
    mock_audio.last_reason = reason;
    if (client != NULL) {
        client->ended(context, reason, 0);
    }
}
/* The capture task of roundie_audio (audio_in4.c's client). */
static struct {
    bool ready;
    bool busy; /* another capture, or the speaker at another rate */
    roundie_audio_capture_t handle;
    roundie_audio_capture_t next;
    uint32_t owner;
    uint32_t rate;
    uint8_t channels;
    uint32_t opens;
    uint32_t buffered; /* bytes the mock read() hands out */
    uint32_t overruns;
    uint32_t frames;
    bool running;
    const roundie_audio_capture_client_t *client;
    uint32_t context;
    uint32_t ends;
    uint32_t last_reason;
} mock_capture = {.ready = true};
bool roundie_audio_busy(void)
{
    return mock_audio.busy || mock_audio.handle != 0;
}
bool roundie_audio_rate_conflict(bool input, uint32_t rate)
{
    if (input) {
        return mock_audio.handle != 0 && mock_audio.rate != rate;
    }
    return mock_capture.handle != 0 && mock_capture.rate != rate;
}
void roundie_audio_status(roundie_audio_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->initialized = mock_audio.ready;
    out->capture_ready = mock_capture.ready;
    out->microphones = 2;
}
roundie_audio_stream_t roundie_audio_stream_open_client(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                                        uint8_t volume_percent, const roundie_audio_client_t *client,
                                                        uint32_t context)
{
    (void)volume_percent;
    if (!mock_audio.ready || mock_audio.busy || mock_audio.handle != 0 || (channels != 1 && channels != 2) ||
        roundie_audio_rate_conflict(false, sample_rate)) {
        return 0;
    }
    mock_audio.handle = ++mock_audio.next;
    mock_audio.owner = owner;
    mock_audio.rate = sample_rate;
    mock_audio.channels = channels;
    mock_audio.buffered = 0;
    mock_audio.total = 0;
    mock_audio.peak = 0;
    mock_audio.opens++;
    mock_audio.client = client;
    mock_audio.context = context;
    return mock_audio.handle;
}
roundie_audio_stream_t roundie_audio_stream_open(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                                 uint8_t volume_percent)
{
    return roundie_audio_stream_open_client(owner, sample_rate, channels, volume_percent, NULL, 0);
}
void roundie_audio_stream_end(roundie_audio_stream_t stream, uint32_t reason)
{
    if (stream != 0 && stream == mock_audio.handle) {
        mock_audio_ended(reason);
    }
}
bool roundie_audio_stream_info(roundie_audio_stream_t stream, roundie_audio_stream_info_t *out)
{
    memset(out, 0, sizeof(*out));
    if (stream == 0 || stream != mock_audio.handle) {
        return false;
    }
    out->phase = mock_audio.buffered != 0 ? ROUNDIE_PLAYBACK_PLAYING : ROUNDIE_PLAYBACK_WAITING;
    out->buffered = mock_audio.buffered;
    out->writable = ROUNDIE_AUDIO_RING_BYTES - mock_audio.buffered;
    return true;
}
int32_t roundie_audio_stream_writable(roundie_audio_stream_t stream)
{
    return stream != 0 && stream == mock_audio.handle ? (int32_t)(ROUNDIE_AUDIO_RING_BYTES - mock_audio.buffered) : -1;
}
int32_t roundie_audio_stream_write(roundie_audio_stream_t stream, const void *pcm, uint32_t bytes)
{
    if (stream == 0 || stream != mock_audio.handle) {
        return -1;
    }
    uint32_t frame = mock_audio.channels * 2U;
    uint32_t take = bytes - bytes % frame;
    if (take > ROUNDIE_AUDIO_RING_BYTES - mock_audio.buffered) {
        take = ROUNDIE_AUDIO_RING_BYTES - mock_audio.buffered;
    }
    const int16_t *samples = pcm;
    for (uint32_t i = 0; i < take / 2U; i++) {
        int32_t value = samples[i] < 0 ? -samples[i] : samples[i];
        mock_audio.peak = value > mock_audio.peak ? value : mock_audio.peak;
    }
    mock_audio.buffered += take;
    mock_audio.total += take;
    return (int32_t)take;
}
void roundie_audio_stream_close(roundie_audio_stream_t stream, bool drain)
{
    if (stream != 0 && stream == mock_audio.handle) {
        mock_audio.closes++;
        mock_audio.drained += drain;
        if (mock_audio.client != NULL) {
            /* A client stream drains on the audio task: the test ends it. */
            return;
        }
        mock_audio.handle = 0;
    }
}
static void mock_capture_ended(uint32_t reason)
{
    const roundie_audio_capture_client_t *client = mock_capture.client;
    uint32_t context = mock_capture.context;
    mock_capture.handle = 0;
    mock_capture.client = NULL;
    mock_capture.ends++;
    mock_capture.last_reason = reason;
    if (client != NULL) {
        client->ended(context, reason, mock_capture.overruns, mock_capture.frames);
    }
}
esp_err_t roundie_audio_capture_open(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                     const roundie_audio_capture_client_t *client, uint32_t context,
                                     roundie_audio_capture_t *out)
{
    *out = 0;
    if (!mock_capture.ready) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (mock_capture.busy || mock_capture.handle != 0 || roundie_audio_rate_conflict(true, sample_rate)) {
        return ESP_ERR_INVALID_STATE;
    }
    mock_capture.handle = ++mock_capture.next;
    mock_capture.owner = owner;
    mock_capture.rate = sample_rate;
    mock_capture.channels = channels;
    mock_capture.opens++;
    mock_capture.buffered = 0;
    mock_capture.overruns = 0;
    mock_capture.frames = 0;
    mock_capture.running = false;
    mock_capture.client = client;
    mock_capture.context = context;
    *out = mock_capture.handle;
    return ESP_OK;
}
int32_t roundie_audio_capture_read(roundie_audio_capture_t capture, void *out, uint32_t capacity)
{
    if (capture == 0 || capture != mock_capture.handle) {
        return -1;
    }
    uint32_t frame = mock_capture.channels * 2U;
    uint32_t take = capacity < mock_capture.buffered ? capacity : mock_capture.buffered;
    take -= take % frame;
    int16_t *samples = out;
    for (uint32_t i = 0; i < take / 2U; i++) {
        samples[i] = (int16_t)(1000 + i);
    }
    mock_capture.buffered -= take;
    return (int32_t)take;
}
bool roundie_audio_capture_info(roundie_audio_capture_t capture, roundie_audio_capture_info_t *out)
{
    memset(out, 0, sizeof(*out));
    if (capture == 0 || capture != mock_capture.handle) {
        return false;
    }
    out->buffered = mock_capture.buffered;
    out->overruns = mock_capture.overruns;
    out->frames = mock_capture.frames;
    out->peak[0] = 1200;
    out->peak[1] = 34;
    out->running = mock_capture.running;
    return true;
}
void roundie_audio_capture_end(roundie_audio_capture_t capture, uint32_t reason)
{
    if (capture != 0 && capture == mock_capture.handle) {
        mock_capture_ended(reason);
    }
}

bool roundie_audio_release_owner(uint32_t owner, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (mock_audio.handle != 0 && mock_audio.owner == owner) {
        mock_audio.releases++;
        mock_audio_ended(ROUNDIE_AUDIO_END_CLOSED);
    }
    if (mock_capture.handle != 0 && mock_capture.owner == owner) {
        mock_capture_ended(ROUNDIE_AUDIO_END_CLOSED);
    }
    return true;
}

/* ABI 1/2 regression executable does not own GUI resources. ABI 3 exercises
 * the real bridge and LVGL backend in the dedicated UI integration harness. */
#ifndef ROUNDIE_UI_INTEGRATION
void roundie_ui_status(roundie_ui_status_t *out) { memset(out, 0, sizeof(*out)); }
void roundie_ui_close_admission(uint32_t generation) { (void)generation; }
static void (*ui_error_wake)(void); /* registered by the manager (E5b) */
void roundie_ui_set_error_wake(void (*wake)(void)) { ui_error_wake = wake; }
bool roundie_ui_open(uint32_t generation, roundie_ui_event_sink_t sink)
{ (void)generation; (void)sink; return false; }
bool roundie_ui_transition(uint32_t generation, roundie_ui_transition_t operation)
{ (void)generation; (void)operation; return false; }
bool roundie_ui_retire(uint32_t generation) { (void)generation; return false; }
uint32_t roundie_ui_create(uint32_t generation, const rep_ui_widget_v2_t *widget)
{ (void)generation; (void)widget; return 0; }
bool roundie_ui_shadow(uint32_t generation, uint32_t widget, int32_t *committed,
                       int32_t *requested, uint32_t *pending)
{ (void)generation; (void)widget; (void)committed; (void)requested; (void)pending; return false; }
int32_t roundie_ui_update(uint32_t generation, const rep_ui_update_t *update)
{ (void)generation; (void)update; return -1; }
int32_t roundie_ui_destroy(uint32_t generation, uint32_t view)
{ (void)generation; (void)view; return -1; }
bool roundie_ui_event_valid(uint32_t generation, uint32_t type, uint32_t widget, uint32_t payload)
{ (void)generation; (void)type; (void)widget; (void)payload; return false; }
void roundie_ui_delivered(uint32_t generation, uint32_t latency_us)
{ (void)generation; (void)latency_us; }
#endif

static unsigned live_bytes;
static unsigned allocations_live;
static unsigned load_count;
static unsigned deinit_count;
static unsigned callback_count;
static unsigned mode;
static bool fail_alloc;
static bool fail_task;
static bool fail_queue;
static bool fail_send;
static TaskHandle_t current_task = (void *)1;
static uintptr_t (*resolve)(const char *);
static const rep_api_t *app_api;
static uint32_t previous_instance;
static int64_t mock_clock = 100000;
static int64_t mock_step = 1000; /* 0 freezes time for the budget tests. */
static uint32_t event_cost_us;   /* Mock time a USER event callback takes. */
static unsigned runtime_mode;
static const rep_api_v2_t *runtime_api;
static uint32_t runtime_callbacks[7];
static uint32_t values[32];
static unsigned value_count;
static uint32_t old_timer;
static void *runtime_memory;

static unsigned digests;
bool roundie_elf_crash_digest(const uint8_t *bytes, size_t size, uint8_t digest[32])
{
    digests++;
    for (unsigned i = 0; i < 32; i++) {
        digest[i] = (uint8_t)(bytes[i % size] + i);
    }
    return true;
}

/* Application log lines written to the console ("rep_app"), the last one
 * formatted: the log functions must only queue them (log_ring.h). */
static unsigned app_lines;
static char app_line[256];
void mock_log(const char *tag, const char *format, ...)
{
    if (strcmp(tag, "rep_app") == 0) {
        va_list arguments;
        va_start(arguments, format);
        vsnprintf(app_line, sizeof(app_line), format, arguments);
        va_end(arguments);
        app_lines++;
    }
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return current_task; }
int64_t esp_timer_get_time(void) { return mock_clock += mock_step; }
void *heap_caps_malloc(size_t bytes, unsigned caps)
{
    (void)caps;
    if (fail_alloc) {
        return NULL;
    }
    size_t *allocation = calloc(1, bytes + sizeof(max_align_t));
    assert(allocation != NULL);
    *allocation = bytes;
    live_bytes += bytes;
    allocations_live++;
    return (char *)allocation + sizeof(max_align_t);
}
/* Same accounting; the host does not check the alignment. */
void *heap_caps_aligned_alloc(size_t alignment, size_t bytes, unsigned caps)
{
    (void)alignment;
    return heap_caps_malloc(bytes, caps);
}
void heap_caps_free(void *pointer)
{
    if (pointer != NULL) {
        size_t *allocation = (size_t *)((char *)pointer - sizeof(max_align_t));
        live_bytes -= *allocation;
        allocations_live--;
        free(allocation);
    }
}
size_t heap_caps_get_free_size(unsigned caps) { (void)caps; return 1000000 - live_bytes; }
size_t heap_caps_get_largest_free_block(unsigned caps) { return heap_caps_get_free_size(caps); }
void elf_set_symbol_resolver(uintptr_t (*function)(const char *)) { resolve = function; }
int esp_elf_init(esp_elf_t *elf)
{
    memset(elf, 0, sizeof(*elf));
    return mode == 3 ? -12 : 0;
}

static int32_t callback(const rep_app_context_t *context)
{
    callback_count++;
    assert(context->event == REP_EVENT_START && context->instance != previous_instance);
    if (previous_instance != 0) {
        assert(app_api->alloc(previous_instance, 4) == NULL);
    }
    previous_instance = context->instance;
    assert(!roundie_elf_prepare());
    assert(!roundie_elf_execute(NULL, 0));
    assert(app_api->log(context->instance, (void *)1, 5) == -1);
    assert(app_api->alloc(context->instance, 4097) == NULL);
    fail_alloc = true;
    assert(app_api->alloc(context->instance, 8) == NULL);
    fail_alloc = false;
    void *a = app_api->alloc(context->instance, 32);
    assert(a != NULL);
    memcpy(a, "hello", 5);
    assert(app_api->log(context->instance, a, 5) == 0);
    assert(app_api->monotonic_ms(context->instance) != 0);
    current_task = (void *)2;
    assert(app_api->alloc(context->instance, 4) == NULL);
    assert(app_api->release(context->instance, a) == -1);
    current_task = (void *)1;
    assert(app_api->release(context->instance, a) == 0);
    assert(app_api->release(context->instance, a) == -1);
    /* Intentionally retained SDK memory must be reclaimed after callback. */
    assert(app_api->alloc(context->instance, 64) != NULL);
    assert(app_api->alloc(context->instance, 64) != NULL);
    return mode == 6 ? -7 : 42;
}

static rep_app_descriptor_t descriptor = {REP_ABI_VERSION, sizeof(descriptor), callback};
static const rep_app_descriptor_t *entry(const rep_api_t *table)
{
    app_api = table;
    assert(rep_abi_v1(1) == table && rep_abi_v1(99) == NULL);
    if (mode == 4) {
        return NULL;
    }
    descriptor.abi_version = mode == 5 ? 99 : REP_ABI_VERSION;
    return &descriptor;
}

static int32_t runtime_init(const rep_context_v2_t *context)
{
    runtime_callbacks[0]++;
    assert(roundie_elf_crash_current_phase() == ROUNDIE_ELF_PHASE_CALLBACK);
    assert(context->abi_version == 2 && context->struct_size == sizeof(*context));
    assert(runtime_api->alloc(context->instance, 0) == NULL);
    assert(runtime_api->alloc(context->instance, UINT32_MAX) == NULL);
    assert(runtime_api->alloc(context->instance - 1, 1) == NULL);
    runtime_memory = runtime_api->alloc(context->instance, 32);
    assert(runtime_memory != NULL);
    assert(runtime_api->release(context->instance, (void *)1) == -1);
    assert(runtime_api->timer_cancel(context->instance, old_timer) == -1);
    uint32_t handle = runtime_api->timer_start(context->instance, 50);
    assert(handle != 0 && runtime_api->timer_start(context->instance, 50) == 0);
    assert(runtime_api->timer_cancel(context->instance - 1, handle) == -1);
    assert(runtime_api->timer_cancel(context->instance, handle) == 0);
    assert(runtime_api->timer_cancel(context->instance, handle) == -1);
    old_timer = handle;
    /* Exhaust both allocation-count and aggregate limits without overflow. */
    void *a = runtime_api->alloc(context->instance, 32);
    void *b = runtime_api->alloc(context->instance, 32);
    void *c = runtime_api->alloc(context->instance, 4000);
    assert(a != NULL && b != NULL && c != NULL);
    assert(runtime_api->alloc(context->instance, 1) == NULL);
    assert(runtime_api->release(context->instance, a) == 0);
    assert(runtime_api->release(context->instance, a) == -1);
    assert(runtime_api->release(context->instance, b) == 0);
    assert(runtime_api->release(context->instance, c) == 0);
    return runtime_mode == 1 ? -11 : 0;
}

static int32_t runtime_start(const rep_context_v2_t *context)
{
    runtime_callbacks[1]++;
    assert(roundie_elf_crash_current_phase() == ROUNDIE_ELF_PHASE_CALLBACK);
    assert(runtime_api->timer_start(context->instance, 250) != 0);
    return runtime_mode == 2 ? -12 : 0;
}

static int32_t runtime_event(const rep_context_v2_t *context, const rep_event_v2_t *event)
{
    runtime_callbacks[2]++;
    assert(callback_active);
    assert(roundie_elf_crash_current_phase() == ROUNDIE_ELF_PHASE_CALLBACK);
    /* ABI 2 knows only these; the event example returns -4 for any other. */
    assert(event->type == REP2_EVENT_TIMER || event->type == REP2_EVENT_USER);
    unsigned before = runtime_callbacks[2];
    roundie_elf_step(esp_timer_get_time()); /* Callback recursion is refused. */
    assert(before == runtime_callbacks[2]);
    if (event->type == REP2_EVENT_USER) {
        assert(value_count < 32);
        values[value_count++] = event->value;
        mock_clock += event_cost_us;
    }
    if (runtime_mode == 10) {
        unsigned deinit_before = deinit_count;
        roundie_elf_set_allowed(false);
        assert(roundie_elf_post(context->instance, 9) == ESP_ERR_INVALID_STATE);
        roundie_elf_step(esp_timer_get_time());
        assert(deinit_count == deinit_before && image.ptext != NULL);
    }
    return runtime_mode == 5 ? -15 : 0;
}

static int32_t runtime_suspend(const rep_context_v2_t *context)
{
    (void)context;
    runtime_callbacks[3]++;
    return runtime_mode == 6 ? -16 : 0;
}
static int32_t runtime_resume(const rep_context_v2_t *context)
{
    (void)context;
    runtime_callbacks[4]++;
    return runtime_mode == 7 ? -17 : 0;
}
static int32_t runtime_stop(const rep_context_v2_t *context)
{
    runtime_callbacks[5]++;
    assert(roundie_elf_crash_current_phase() == ROUNDIE_ELF_PHASE_CALLBACK);
    assert(runtime_api->alloc(context->instance, 8) == NULL);
    assert(roundie_elf_post(context->instance, 8) == ESP_ERR_INVALID_STATE);
    return runtime_mode == 8 ? -18 : 0;
}
static int32_t runtime_destroy(const rep_context_v2_t *context)
{
    runtime_callbacks[6]++;
    assert(roundie_elf_crash_current_phase() == ROUNDIE_ELF_PHASE_CALLBACK);
    if (runtime_memory != NULL && runtime_mode != 11) {
        assert(runtime_api->release(context->instance, runtime_memory) == 0);
    }
    runtime_memory = NULL;
    return runtime_mode == 9 ? -19 : 0;
}
static rep_descriptor_v2_t runtime_descriptor = {
    2, sizeof(runtime_descriptor), runtime_init, runtime_start, runtime_event,
    runtime_suspend, runtime_resume, runtime_stop, runtime_destroy,
};
static const rep_descriptor_v2_t *runtime_entry(const rep_api_v2_t *table)
{
    runtime_api = table;
    assert(rep_abi_v2(2) == table && rep_abi_v2(1) == NULL && rep_abi_v1(1) == NULL);
    runtime_descriptor.struct_size = runtime_mode == 3 ? 4 : sizeof(runtime_descriptor);
    runtime_descriptor.on_event = runtime_mode == 4 ? NULL : runtime_event;
    return &runtime_descriptor;
}

/* ABI 4 host application driving the manager's core v1 table. abi4_mode:
 * 0 full lifecycle, 1 init fails after allocating, 2 descriptor size wrong,
 * 3 handles of the previous instance are stale and on_event fails. The data
 * section is abi4_data; locals are on the executor stack and rejected. */
static unsigned abi4_mode;
static const rep_core_v1_t *abi4_core;
static unsigned abi4_calls[7]; /* init start event suspend resume stop destroy */
static rep_handle_t abi4_previous[2];
static const void **abi4_foreign; /* a driver local: above the callback's stack */
static struct {
    const void *table;
    rep_service_info_t info;
    rep_limits_t limits;
    rep_system_info_t system;
    rep_handle_status_t handle;
    uint64_t now;
    void *memory;
    void *kept;
    rep_handle_t timers[6];
    rep_event_v4_t events[8];
    uint32_t event_count;
    uint32_t words[4];
    char text[8];
    rep_handle_t ops[8];
    uint32_t tokens[8];
    uint32_t late[2];     /* mode 4: submitted detached in on_stop, on_destroy */
    uint8_t storage_data[REP_STORAGE_IO_MAX]; /* written from image memory */
    rep_handle_t storage_ops[24];
    rep_power_battery_t battery;
    rep_handle_t power_subs[REP4_SUB_SLOTS + 1];
    rep_handle_t leases[3]; /* by kind - 1; [2] for refused acquisitions */
    rep_display_info_t display_info;
    rep_display_state_t display_state;
    rep_handle_t display_subs[2];
    rep_motion_info_t motion_info;
    rep_motion_sample_t motion_latest;
    rep_handle_t motion_subs[2];
    rep_audio_out_info_t audio_info;
    rep_audio_out_state_t audio_state;
    rep_handle_t audio_sub;
    rep_handle_t audio_sessions[6];
    int16_t audio_pcm[32];
    rep_audio_in_info_t input_info;
    rep_audio_in_state_t input_state;
    rep_handle_t input_sub;
    rep_handle_t input_sessions[6];
    int16_t input_pcm[32];
} abi4_data;

/* Mode 4 holds the instance from on_start (section 8.4 step 6); modes 4 and
 * 5 submit operations as a service function would, from the callback. */
#define ABI4_OPS 8U
#define ABI4_TEST_SERVICE REP_SVC_HTTP /* a service without a built-in release hook */
#define ABI4_TOKENS 8192U
static _Atomic unsigned abi4_released[ABI4_TOKENS];   /* by the release hook */
static _Atomic unsigned abi4_worker_freed[ABI4_TOKENS]; /* by the worker */

static int64_t abi4_event_cost_us;   /* mock time each on_event takes */
static bool abi4_control_in_event;   /* on_event requests SUSPEND once */

static void abi4_release_hook(uint32_t token)
{
    assert(token < ABI4_TOKENS);
    abi4_released[token]++;
}

/* Lifecycle hooks of two test services (EABI-F D1): each call appends
 * service << 8 | hook, hook 1 stop, 2 suspend, 3 resume. */
#define ABI4_HOOK_SERVICE REP_SVC_NETWORK /* added after ABI4_TEST_SERVICE */
static uint32_t abi4_hooks[16];
static uint32_t abi4_hook_count;

static void abi4_hook(uint32_t entry)
{
    if (abi4_hook_count < 16) { /* other tests only count */
        abi4_hooks[abi4_hook_count] = entry;
    }
    abi4_hook_count++;
}

static void abi4_test_stop(void)
{
    abi4_hook(ABI4_TEST_SERVICE << 8 | 1U);
}

static void abi4_test_suspend(void)
{
    abi4_hook(ABI4_TEST_SERVICE << 8 | 2U);
}

static void abi4_test_resume(void)
{
    abi4_hook(ABI4_TEST_SERVICE << 8 | 3U);
}

static void abi4_second_stop(void)
{
    abi4_hook(ABI4_HOOK_SERVICE << 8 | 1U);
}

static void abi4_second_suspend(void)
{
    abi4_hook(ABI4_HOOK_SERVICE << 8 | 2U);
}

static void abi4_second_resume(void)
{
    abi4_hook(ABI4_HOOK_SERVICE << 8 | 3U);
}

static const roundie_elf_service_ops_t abi4_test_ops = {abi4_test_stop, abi4_test_suspend, abi4_test_resume,
                                                        abi4_release_hook, NULL};
static const roundie_elf_service_ops_t abi4_second_ops = {abi4_second_stop, abi4_second_suspend,
                                                          abi4_second_resume, NULL, NULL};
static const rep_table_header_t abi4_test_table = {ABI4_TEST_SERVICE, 1, 0, sizeof(rep_table_header_t), 0};
static const rep_table_header_t abi4_second_table = {ABI4_HOOK_SERVICE, 1, 0, sizeof(rep_table_header_t), 0};


/* Mode 6: an application of the storage service (section 12.12) that uses
 * only its table. storage_plan picks what on_start submits; completions are
 * recorded by handle, and some plans submit the next operation from on_event.
 * The test thread plays io_worker with roundie_elf_storage4_poll(). */
enum {
    STORAGE_BASIC = 1,
    STORAGE_CANCEL,
    STORAGE_FILES,
    STORAGE_BYTES,
    STORAGE_STOP,
    STORAGE_UNBOUND,
    STORAGE_RACE,
    STORAGE_UNDECLARED,
    STORAGE_RUNNING,
    STORAGE_PUBLISH,
    STORAGE_SAVE,     /* on_stop and on_destroy save state (section 8.3) */
    STORAGE_RELAUNCH, /* reads what the previous instance saved */
};
static unsigned storage_plan;
static const rep_storage_service_v1_t *storage_app;
static int32_t storage_status[24];          /* by submission index; 1 = pending */
static rep_storage_completion_t storage_done[24];
static uint32_t storage_count;              /* operations submitted */
static uint32_t storage_completed;
static char storage_back[16];               /* what a read returned */
static uint32_t storage_back_length;
static const char storage_foreign_name[] = "foreign"; /* not application memory */
static bool storage_cancelled_running;      /* STORAGE_RUNNING: the timer cancelled */

static void storage_track(rep_handle_t handle)
{
    assert(handle != 0 && storage_count < 24U);
    abi4_data.storage_ops[storage_count] = handle;
    storage_status[storage_count] = 1;
    storage_count++;
}

/* io_worker's wake (E5b): counts roundie_elf_worker_wake() calls. */
static unsigned worker_wakes;

static void count_worker_wake(void)
{
    worker_wakes++;
}

/* Writes "<prefix><n>" with length bytes of image memory. An accepted
 * operation wakes io_worker, which no longer polls for it (E5b). */
static int32_t storage_write_numbered(uint32_t id, char prefix, uint32_t n, uint32_t length)
{
    char name[8];
    snprintf(name, sizeof(name), "%c%u", prefix, (unsigned)n);
    rep_handle_t handle = 0;
    unsigned wakes = worker_wakes;
    int32_t result = storage_app->write(id, name, abi4_data.storage_data, length, &handle);
    if (result == REP_OK) {
        assert(worker_wakes > wakes);
        storage_track(handle);
    }
    return result;
}

static int32_t storage_start(uint32_t id)
{
    const void *table = NULL;
    if (storage_plan == STORAGE_UNDECLARED) {
        assert(abi4_core->service_get(id, REP_SVC_STORAGE, 1, 0, &table) == REP_ERR_DENIED && table == NULL);
        return REP_OK;
    }
    assert(abi4_core->service_get(id, REP_SVC_STORAGE, 1, 0, &table) == REP_OK && table != NULL);
    storage_app = table;
    const rep_storage_service_v1_t *s = storage_app;
    rep_handle_t handle = 1;
    char text[8] = "hello";
    char a_txt[8] = "a.txt"; /* names on the callback stack */
    if (storage_plan == STORAGE_UNBOUND) {
        assert(s->read(id, a_txt, 0, 4, &handle) == REP_ERR_UNAVAILABLE && handle == 0);
        return REP_OK;
    }
    if (storage_plan == STORAGE_BASIC) {
        /* Refused at the call; nothing is submitted. */
        char bad[REP_STORAGE_NAME_MAX + 1];
        memset(bad, 'a', sizeof(bad) - 1);
        bad[sizeof(bad) - 1] = '\0';
        assert(s->write(id, bad, text, 5, &handle) == REP_ERR_INVALID && handle == 0); /* no NUL in 32 */
        bad[REP_STORAGE_NAME_MAX - 1] = '\0';
        assert(s->write(id, bad, text, 5, &handle) == REP_OK); /* 31 bytes: the longest */
        storage_track(handle);
        assert(s->remove(id, bad, &handle) == REP_OK);
        storage_track(handle);
        char empty[1] = "";
        char dot[4] = ".a";
        char slash[4] = "a/b";
        char up[4] = "..";
        char space[4] = "a b";
        assert(s->write(id, empty, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, dot, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, slash, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, up, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, space, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, NULL, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, storage_foreign_name, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, a_txt, text, 5, NULL) == REP_ERR_INVALID);
        assert(s->write(id + 1U, a_txt, text, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, a_txt, NULL, 5, &handle) == REP_ERR_INVALID);
        assert(s->write(id, a_txt, text, REP_STORAGE_IO_MAX + 1U, &handle) == REP_ERR_INVALID);
        assert(s->read(id, a_txt, 0, 0, &handle) == REP_ERR_INVALID);
        assert(s->read(id, a_txt, 0, REP_STORAGE_IO_MAX + 1U, &handle) == REP_ERR_INVALID);
        assert(handle == 0);
        return REP_OK; /* the rest from on_event, once the queue has room */
    }
    if (storage_plan == STORAGE_CANCEL) {
        assert(s->write(id, a_txt, text, 5, &handle) == REP_OK);
        storage_track(handle);
        memcpy(text, "XXXX", 5); /* the call copied the data: nothing changes */
        assert(s->write(id, a_txt, text, 4, &handle) == REP_OK);
        storage_track(handle);
        assert(s->cancel(id, handle) == REP_OK);
        assert(s->cancel(id, handle) == REP_OK); /* a request: idempotent */
        assert(s->cancel(id, handle + 1U) == REP_ERR_STALE);
        assert(s->read(id, a_txt, 0, 16, &handle) == REP_OK);
        storage_track(handle);
        uint32_t length = 9;
        char back[4];
        assert(s->result(id, handle, 0, back, sizeof(back), &length) == REP_ERR_BUSY && length == 0);
        return REP_OK;
    }
    if (storage_plan == STORAGE_RUNNING) {
        /* The timer fires while the worker runs the write (see the driver). */
        char c0[4] = "c0";
        assert(s->write(id, c0, text, 5, &handle) == REP_OK);
        storage_track(handle);
        rep_handle_t timer = 0;
        assert(abi4_core->timer_start(id, 1000000, REP_TIMER_F_ONE_SHOT, &timer) == REP_OK);
        return REP_OK;
    }
    if (storage_plan == STORAGE_PUBLISH) {
        /* The worker is held right after it publishes the read (see the driver). */
        assert(s->write(id, a_txt, text, 5, &handle) == REP_OK);
        storage_track(handle);
        assert(s->read(id, a_txt, 0, 16, &handle) == REP_OK);
        storage_track(handle);
        return REP_OK;
    }
    if (storage_plan == STORAGE_FILES || storage_plan == STORAGE_BYTES) {
        assert(storage_write_numbered(id, 'f', 0, storage_plan == STORAGE_FILES ? 1U : REP_STORAGE_IO_MAX) ==
               REP_OK);
        return REP_OK;
    }
    if (storage_plan == STORAGE_RACE) {
        /* Jobs of the previous instance may still wait for the worker thread:
         * the queue is shared, so BUSY is a valid answer here. */
        uint32_t i = 0;
        int32_t result = REP_OK;
        while (i < ROUNDIE_ELF_STORAGE4_JOBS && result == REP_OK) {
            result = storage_write_numbered(id, 'q', i, 64);
            i++;
        }
        assert(result == REP_OK || result == REP_ERR_BUSY);
        return REP_OK;
    }
    if (storage_plan == STORAGE_SAVE) {
        char s0[4] = "s0";
        assert(s->write(id, s0, text, 5, &handle) == REP_OK); /* accepted before STOP */
        storage_track(handle);
        return REP_OK;
    }
    if (storage_plan == STORAGE_RELAUNCH) {
        char state[8] = "state";
        assert(s->read(id, state, 0, 16, &handle) == REP_OK); /* queued behind the old jobs */
        storage_track(handle);
        return REP_OK;
    }
    /* STORAGE_STOP: fill the queue (a write, a cancelled write, a read, a
     * write); the fifth is refused. */
    assert(storage_write_numbered(id, 'q', 0, 64) == REP_OK);
    assert(storage_write_numbered(id, 'q', 1, 64) == REP_OK);
    assert(s->cancel(id, abi4_data.storage_ops[1]) == REP_OK);
    char q0[4] = "q0";
    assert(s->read(id, q0, 0, 16, &handle) == REP_OK);
    storage_track(handle);
    assert(storage_write_numbered(id, 'q', 3, 64) == REP_OK);
    assert(storage_write_numbered(id, 'q', 9, 64) == REP_ERR_BUSY);
    return REP_OK;
}

/* Section 8.3: writes and removes submitted during teardown are accepted
 * without a handle and run after the instance ended; reads are refused. */
static void storage_teardown(uint32_t id, bool destroy)
{
    if (storage_plan != STORAGE_SAVE) {
        return;
    }
    const rep_storage_service_v1_t *s = storage_app;
    rep_handle_t handle = 7;
    if (destroy) {
        char last[8] = "last";
        char text[8] = "bye";
        assert(s->write(id, last, text, 3, &handle) == REP_OK && handle == 0);
        return;
    }
    char state[8] = "state";
    char s0[4] = "s0";
    char text[8] = "saved";
    assert(s->read(id, state, 0, 4, &handle) == REP_ERR_STOPPING && handle == 0);
    handle = 7;
    assert(s->write(id, state, text, 5, &handle) == REP_OK && handle == 0);
    memcpy(text, "XXXXX", 5); /* copied at the call */
    handle = 7;
    assert(s->remove(id, s0, &handle) == REP_OK && handle == 0);
    /* Checked like any call: a bad name is still refused. */
    char bad[4] = "../";
    assert(s->write(id, bad, text, 5, &handle) == REP_ERR_INVALID);
    /* The queue holds four jobs: s0, state, the remove and on_destroy's. */
    assert(s->cancel(id, abi4_data.storage_ops[0]) == REP_ERR_STALE); /* closed at STOP */
}

static int32_t storage_event(uint32_t id, const rep_event_v4_t *event)
{
    if (event->service == REP_SVC_CORE && event->kind == REP_CORE_EVENT_TIMER) {
        assert(storage_plan == STORAGE_RUNNING && !storage_cancelled_running);
        assert(storage_app->cancel(id, abi4_data.storage_ops[0]) == REP_OK);
        storage_cancelled_running = true;
        return REP_OK;
    }
    assert(event->kind == REP_EVENT_COMPLETED && event->service == REP_SVC_STORAGE);
    assert(event->payload_length == sizeof(rep_storage_completion_t));
    uint32_t index = 0;
    while (index < storage_count && abi4_data.storage_ops[index] != event->handle) {
        index++;
    }
    assert(index < storage_count && storage_status[index] == 1);
    storage_status[index] = event->status;
    memcpy(&storage_done[index], event->data, sizeof(storage_done[index]));
    storage_completed++;
    const rep_storage_service_v1_t *s = storage_app;
    rep_handle_t handle = 0;
    uint32_t length = 0;
    char back[16];
    char a_txt[8] = "a.txt";
    char missing[8] = "missing";
    char gone[8] = "gone";
    if (storage_plan == STORAGE_BASIC && storage_completed == 2U) {
        /* The queue is empty again: write, read it back, the absent cases. */
        char text[8] = "hello";
        assert(s->write(id, a_txt, text, 5, &handle) == REP_OK);
        storage_track(handle);
        assert(s->read(id, a_txt, 1, 16, &handle) == REP_OK);
        storage_track(handle);
        assert(s->read(id, missing, 0, 4, &handle) == REP_OK);
        storage_track(handle);
        assert(s->remove(id, gone, &handle) == REP_OK);
        storage_track(handle);
        assert(s->read(id, a_txt, 0, 4, &handle) == REP_ERR_BUSY); /* four jobs at most */
        assert(handle == 0);
    }
    bool reads_back = storage_plan == STORAGE_BASIC || storage_plan == STORAGE_CANCEL ||
        storage_plan == STORAGE_PUBLISH || storage_plan == STORAGE_RELAUNCH;
    if (reads_back && event->status == REP_OK &&
        storage_done[index].bytes != 0 && s->result(id, event->handle, 0, back, 0, &length) == REP_OK) {
        /* A read: copy out in two parts, into the callback's stack. */
        assert(length == 0);
        assert(s->result(id, event->handle, 0, back, 2, &length) == REP_OK && length == 2);
        assert(s->result(id, event->handle, 2, back + 2, sizeof(back) - 2, &length) == REP_OK);
        storage_back_length = length + 2U;
        assert(storage_back_length == storage_done[index].bytes && storage_back_length < sizeof(storage_back));
        memcpy(storage_back, back, storage_back_length);
        assert(s->result(id, event->handle, storage_back_length, back, 1, &length) == REP_OK && length == 0);
        assert(s->result(id, event->handle, storage_back_length + 1U, back, 1, &length) == REP_ERR_INVALID);
        assert(s->result(id, event->handle, 0, NULL, 4, &length) == REP_ERR_INVALID);
    } else if (reads_back) {
        /* No data: a write, a remove or a failed read. */
        assert(s->result(id, event->handle, 0, back, sizeof(back), &length) == REP_ERR_INVALID);
    }
    if (storage_plan == STORAGE_FILES && storage_count < CONFIG_ROUNDIE_REP4_STORAGE_FILES + 1U) {
        assert(storage_write_numbered(id, 'f', storage_count, 1) == REP_OK);
    }
    if (storage_plan == STORAGE_BYTES && storage_count < 4U) {
        /* f1 fits, f2 would exceed the quota, then f1 is replaced in place. */
        uint32_t n = storage_count == 3U ? 1U : storage_count;
        assert(storage_write_numbered(id, 'f', n, REP_STORAGE_IO_MAX) == REP_OK);
    } else if (storage_plan == STORAGE_BYTES && storage_count == 4U) {
        /* Exactly the rest of the quota still fits. */
        uint32_t rest = CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES - 2U * REP_STORAGE_IO_MAX;
        assert(storage_write_numbered(id, 'f', 2, rest) == REP_OK);
    }
    /* Close every handle but the last; the system closes that one at stop. */
    if (storage_completed != storage_count || storage_plan == STORAGE_RACE || storage_plan == STORAGE_PUBLISH) {
        assert(abi4_core->handle_close(id, event->handle) == REP_OK);
        assert(s->result(id, event->handle, 0, back, sizeof(back), &length) == REP_ERR_STALE);
    }
    return REP_OK;
}

/* Mode 7: an application of the power service (section 12.10) that uses only
 * its table. on_start checks the arguments and subscribes; on_event records
 * the power events and runs the action the test thread set before the step. */
enum {
    POWER_UNDECLARED = 1,
    POWER_BASIC,
    POWER_LIMIT,
    POWER_LEASE, /* minor 1 leases, driven by a periodic timer */
};
enum {
    POWER_ACT_NONE = 0,
    POWER_ACT_CLOSE_SECOND, /* close power_subs[1] */
    POWER_ACT_SUBSCRIBE,    /* subscribe power_subs[2] */
};
#define POWER_TEST_FEATURES (REP_POWER_F_BATTERY | REP_POWER_F_PERCENT | REP_POWER_F_VOLTAGE | REP_POWER_F_CURRENT | \
                             REP_POWER_F_LEASE_KEEP_SCREEN_ON | REP_POWER_F_LEASE_BRIGHTNESS)
static unsigned power_plan;
static unsigned power_action;
static const rep_power_service_v1_t *power_app;
static rep_event_v4_t power_events[16];
static uint32_t power_event_count;
static int32_t power_read_status;           /* battery() from the last on_event */
static uint32_t power_subscribed;
static uint32_t power_outstanding;         /* POWER_LIMIT: before subscribing */

/* Plan POWER_LEASE (section 11): the test thread sets lease_action, then
 * lets the timer fire; on_event runs it and records the leases' ends. */
enum {
    LEASE_ACT_NONE = 0,
    LEASE_ACT_ACQUIRE,    /* keep-on and brightness 70 */
    LEASE_ACT_RENEW,      /* both */
    LEASE_ACT_CLOSE_KEEP, /* close keep-on, acquire again, renew the closed handle */
    LEASE_ACT_CLOSE_BRIGHT, /* close brightness only */
};
static unsigned lease_action;
static int32_t lease_results[2];
static rep_event_v4_t lease_ends[8];
static uint32_t lease_end_count;

static int32_t lease_start(uint32_t id)
{
    const rep_power_service_v1_t *p = power_app;
    rep_handle_t *leases = abi4_data.leases;
    assert((abi4_data.info.features[0] & (REP_POWER_F_LEASE_KEEP_SCREEN_ON | REP_POWER_F_LEASE_BRIGHTNESS)) ==
           (REP_POWER_F_LEASE_KEEP_SCREEN_ON | REP_POWER_F_LEASE_BRIGHTNESS));
    /* Arguments: kind, value, instance, handle pointer. Nothing is granted. */
    leases[2] = 9;
    assert(p->acquire_lease(id, 0, 0, &leases[2]) == REP_ERR_INVALID && leases[2] == 0);
    assert(p->acquire_lease(id, 3, 0, &leases[2]) == REP_ERR_INVALID);
    assert(p->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 1, &leases[2]) == REP_ERR_INVALID);
    assert(p->acquire_lease(id, REP_POWER_LEASE_BRIGHTNESS, 0, &leases[2]) == REP_ERR_INVALID);
    assert(p->acquire_lease(id, REP_POWER_LEASE_BRIGHTNESS, 101, &leases[2]) == REP_ERR_INVALID);
    assert(p->acquire_lease(id + 1, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &leases[2]) == REP_ERR_INVALID);
    assert(p->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, NULL) == REP_ERR_INVALID);
    assert(p->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 0,
                            (rep_handle_t *)(void *)((char *)abi4_data.words + 2)) == REP_ERR_INVALID);
    assert(leases[2] == 0);
    /* One per kind: a second keep-on is BUSY. */
    assert(p->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &leases[0]) == REP_OK && leases[0] != 0);
    leases[2] = 9;
    assert(p->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &leases[2]) == REP_ERR_BUSY && leases[2] == 0);
    assert(p->acquire_lease(id, REP_POWER_LEASE_BRIGHTNESS, 70, &leases[1]) == REP_OK && leases[1] != 0);
    assert(leases[0] != leases[1]);
    assert(p->renew_lease(id, leases[0]) == REP_OK);
    assert(p->renew_lease(id + 1, leases[0]) == REP_ERR_INVALID);
    assert(p->renew_lease(id, 0) == REP_ERR_STALE);
    abi4_data.handle.struct_size = sizeof(abi4_data.handle);
    assert(abi4_core->handle_status(id, leases[0], &abi4_data.handle) == REP_OK);
    assert(abi4_data.handle.service == REP_SVC_POWER && abi4_data.handle.state == REP_HANDLE_OPEN);
    assert(abi4_core->timer_start(id, 100000, 0, &abi4_data.timers[0]) == REP_OK);
    return REP_OK;
}

static void lease_run_action(uint32_t id)
{
    const rep_power_service_v1_t *p = power_app;
    rep_handle_t *leases = abi4_data.leases;
    if (lease_action == LEASE_ACT_ACQUIRE) {
        lease_results[0] = p->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &leases[2]);
        if (lease_results[0] == REP_OK) {
            leases[0] = leases[2];
        }
        lease_results[1] = p->acquire_lease(id, REP_POWER_LEASE_BRIGHTNESS, 70, &leases[2]);
        if (lease_results[1] == REP_OK) {
            leases[1] = leases[2];
        }
        leases[2] = 0;
    } else if (lease_action == LEASE_ACT_RENEW) {
        lease_results[0] = p->renew_lease(id, leases[0]);
        lease_results[1] = p->renew_lease(id, leases[1]);
    } else if (lease_action == LEASE_ACT_CLOSE_KEEP) {
        /* Released without an event; the slot is free again at once. */
        rep_handle_t closed = leases[0];
        assert(abi4_core->handle_close(id, closed) == REP_OK);
        lease_results[1] = p->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &leases[0]);
        lease_results[0] = p->renew_lease(id, closed);
    } else if (lease_action == LEASE_ACT_CLOSE_BRIGHT) {
        assert(abi4_core->handle_close(id, leases[1]) == REP_OK);
    }
    lease_action = LEASE_ACT_NONE;
}

static void lease_event(uint32_t id, const rep_event_v4_t *event)
{
    assert(event->kind == REP_EVENT_COMPLETED && (event->flags & REP_EVENT_F_TERMINAL) != 0);
    assert(event->payload_length == sizeof(rep_power_lease_end_t));
    assert(event->handle == abi4_data.leases[0] || event->handle == abi4_data.leases[1]);
    assert(lease_end_count < 8U);
    lease_ends[lease_end_count] = *event;
    lease_end_count++;
    /* Ended: the handle stays until closed, like any operation's. */
    assert(abi4_core->handle_close(id, event->handle) == REP_OK);
}

static int32_t power_start(uint32_t id)
{
    const void *table = NULL;
    if (power_plan == POWER_UNDECLARED) {
        assert(abi4_core->service_get(id, REP_SVC_POWER, 1, 0, &table) == REP_ERR_DENIED && table == NULL);
        return REP_OK;
    }
    abi4_data.info.struct_size = sizeof(abi4_data.info);
    assert(abi4_core->service_info(id, REP_SVC_POWER, &abi4_data.info) == REP_OK);
    assert(abi4_data.info.state == REP_SVC_PRESENT && abi4_data.info.major_max == 1);
    assert(abi4_data.info.features[0] == POWER_TEST_FEATURES && abi4_data.info.features[1] == 0);
    assert(abi4_core->service_get(id, REP_SVC_POWER, 1, 0, &table) == REP_OK && table != NULL);
    assert(abi4_core->service_get(id, REP_SVC_POWER, 1, 2, &table) == REP_ERR_UNSUPPORTED);
    assert(abi4_core->service_get(id, REP_SVC_POWER, 1, 1, &table) == REP_OK);
    power_app = table;
    const rep_power_service_v1_t *p = power_app;
    assert(p->header.service == REP_SVC_POWER && p->header.major == 1 && p->header.struct_size == sizeof(*p));
    assert(p->header.minor == 1);
    rep_handle_t *subs = abi4_data.power_subs;
    if (power_plan == POWER_LEASE) {
        return lease_start(id);
    }
    if (power_plan == POWER_LIMIT) {
        roundie_elf_status_t before;
        roundie_elf_status(&before);
        power_outstanding = before.resources_outstanding;
        uint32_t opened = 0;
        while (opened <= REP4_SUB_SLOTS && p->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, &subs[opened]) == REP_OK) {
            opened++;
        }
        assert(opened == REP4_SUB_SLOTS && subs[opened] == 0);
        assert(abi4_core->handle_close(id, subs[0]) == REP_OK);
        assert(p->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, &subs[0]) == REP_OK);
        power_subscribed = opened;
        return REP_OK;
    }
    /* Before the first sample: unavailable, the struct zeroed. */
    memset(&abi4_data.battery, 0xA5, sizeof(abi4_data.battery));
    abi4_data.battery.struct_size = sizeof(abi4_data.battery);
    assert(p->battery(id, &abi4_data.battery) == REP_ERR_UNAVAILABLE);
    assert(abi4_data.battery.struct_size == sizeof(abi4_data.battery) && abi4_data.battery.flags == 0);
    assert(abi4_data.battery.revision == 0 && abi4_data.battery.sampled_us == 0);
    /* Arguments: foreign instance, no struct, a struct too small, bad topic,
     * flags and handle pointers. Nothing is opened. */
    assert(p->battery(id + 1, &abi4_data.battery) == REP_ERR_INVALID);
    assert(p->battery(id, NULL) == REP_ERR_INVALID);
    abi4_data.battery.struct_size = 16;
    assert(p->battery(id, &abi4_data.battery) == REP_ERR_INVALID);
    rep_handle_t *out = &subs[0];
    *out = 9;
    assert(p->subscribe(id, 2, 0, out) == REP_ERR_INVALID && *out == 0);
    assert(p->subscribe(id, REP_POWER_TOPIC_BATTERY, 1, out) == REP_ERR_INVALID && *out == 0);
    assert(p->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, NULL) == REP_ERR_INVALID);
    assert(p->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, (rep_handle_t *)(void *)((char *)abi4_data.words + 2)) ==
           REP_ERR_INVALID);
    assert(p->subscribe(id + 1, REP_POWER_TOPIC_BATTERY, 0, out) == REP_ERR_INVALID);
    assert(roundie_elf_sub_count(REP_SVC_POWER, REP_POWER_TOPIC_BATTERY) == 0);
    /* Two subscriptions; without a sample no first event follows. */
    assert(p->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, &subs[0]) == REP_OK && subs[0] != 0);
    assert(p->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, &subs[1]) == REP_OK && subs[1] != 0);
    assert(subs[0] != subs[1]);
    abi4_data.handle.struct_size = sizeof(abi4_data.handle);
    assert(abi4_core->handle_status(id, subs[0], &abi4_data.handle) == REP_OK);
    assert(abi4_data.handle.service == REP_SVC_POWER && abi4_data.handle.state == REP_HANDLE_OPEN);
    power_subscribed = 2;
    return REP_OK;
}

static int32_t power_event(uint32_t id, const rep_event_v4_t *event)
{
    if (power_plan == POWER_LEASE) {
        if (event->service == REP_SVC_POWER) {
            lease_event(id, event);
        } else {
            lease_run_action(id);
        }
        return REP_OK;
    }
    if (event->service != REP_SVC_POWER) {
        return REP_OK; /* the suspend hook's timer */
    }
    assert(event->kind == REP_POWER_EVENT_BATTERY && event->payload_length == sizeof(rep_power_battery_event_t));
    assert(power_event_count < 16U);
    power_events[power_event_count] = *event;
    power_event_count++;
    abi4_data.battery.struct_size = sizeof(abi4_data.battery);
    power_read_status = power_app->battery(id, &abi4_data.battery);
    if (power_action == POWER_ACT_CLOSE_SECOND) {
        assert(abi4_core->handle_close(id, abi4_data.power_subs[1]) == REP_OK);
        power_subscribed--;
    } else if (power_action == POWER_ACT_SUBSCRIBE) {
        assert(power_app->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, &abi4_data.power_subs[2]) == REP_OK);
        power_subscribed++;
    }
    power_action = POWER_ACT_NONE;
    return REP_OK;
}

/* Mode 8: an application of the display service (section 12.3) that uses
 * only its table: arguments and geometry at start, events and state reads
 * in on_event, closed subscription at stop. */
static const rep_display_service_v1_t *display_app;
static bool display_late; /* the state is known before on_start */
static rep_event_v4_t display_events[8];
static uint32_t display_event_count;
static int32_t display_read_status;

static int32_t display_start(uint32_t id)
{
    const void *table = NULL;
    abi4_data.info.struct_size = sizeof(abi4_data.info);
    assert(abi4_core->service_info(id, REP_SVC_DISPLAY, &abi4_data.info) == REP_OK);
    assert(abi4_data.info.state == REP_SVC_PRESENT && abi4_data.info.major_max == 1);
    assert(abi4_data.info.features[0] == (REP_DISPLAY_F_STATE | REP_DISPLAY_F_BRIGHTNESS));
    assert(abi4_core->service_get(id, REP_SVC_DISPLAY, 1, 1, &table) == REP_ERR_UNSUPPORTED);
    assert(abi4_core->service_get(id, REP_SVC_DISPLAY, 1, 0, &table) == REP_OK && table != NULL);
    display_app = table;
    const rep_display_service_v1_t *d = display_app;
    assert(d->header.service == REP_SVC_DISPLAY && d->header.major == 1 && d->header.minor == 0);
    assert(d->header.struct_size == sizeof(*d));
    /* Geometry: the logical 360 x 360 round screen. */
    rep_display_info_t *info = &abi4_data.display_info;
    memset(info, 0xA5, sizeof(*info));
    info->struct_size = sizeof(*info);
    assert(d->describe(id, info) == REP_OK);
    assert(info->width == 360 && info->height == 360 && info->shape == REP_DISPLAY_SHAPE_ROUND);
    assert(info->visible_radius == 180 && info->safe_inset == 53 && info->reserved == 0);
    assert(info->formats == REP_DISPLAY_FORMAT_RGB565 && info->flags == 0);
    assert(d->describe(id + 1, info) == REP_ERR_INVALID);
    assert(d->describe(id, NULL) == REP_ERR_INVALID);
    info->struct_size = 8;
    assert(d->describe(id, info) == REP_ERR_INVALID);
    rep_display_state_t *state = &abi4_data.display_state;
    memset(state, 0xA5, sizeof(*state));
    state->struct_size = sizeof(*state);
    if (!display_late) {
        /* Before the GUI reports a state: unavailable, zeroed. */
        assert(d->state(id, state) == REP_ERR_UNAVAILABLE);
        assert(state->struct_size == sizeof(*state) && state->revision == 0 && state->state == REP_DISPLAY_OFF);
        assert(state->brightness == 0 && state->flags == 0 && state->changed_us == 0);
    } else {
        assert(d->state(id, state) == REP_OK && state->revision != 0);
    }
    assert(d->state(id + 1, state) == REP_ERR_INVALID);
    rep_handle_t *subs = abi4_data.display_subs;
    subs[0] = 9;
    assert(d->subscribe(id, 2, 0, &subs[0]) == REP_ERR_INVALID && subs[0] == 0);
    assert(d->subscribe(id, REP_DISPLAY_TOPIC_STATE, 1, &subs[0]) == REP_ERR_INVALID && subs[0] == 0);
    assert(d->subscribe(id, REP_DISPLAY_TOPIC_STATE, 0, NULL) == REP_ERR_INVALID);
    assert(d->subscribe(id + 1, REP_DISPLAY_TOPIC_STATE, 0, &subs[0]) == REP_ERR_INVALID);
    assert(d->subscribe(id, REP_DISPLAY_TOPIC_STATE, 0, (rep_handle_t *)(void *)((char *)abi4_data.words + 2)) ==
           REP_ERR_INVALID);
    assert(roundie_elf_sub_count(REP_SVC_DISPLAY, REP_DISPLAY_TOPIC_STATE) == 0);
    assert(d->subscribe(id, REP_DISPLAY_TOPIC_STATE, 0, &subs[0]) == REP_OK && subs[0] != 0);
    return REP_OK;
}

static int32_t display_event(uint32_t id, const rep_event_v4_t *event)
{
    if (event->service != REP_SVC_DISPLAY) {
        return REP_OK;
    }
    assert(event->kind == REP_DISPLAY_EVENT_STATE && event->handle == abi4_data.display_subs[0]);
    assert(event->payload_length == sizeof(rep_display_state_event_t));
    assert(display_event_count < 8U);
    display_events[display_event_count] = *event;
    display_event_count++;
    abi4_data.display_state.struct_size = sizeof(abi4_data.display_state);
    display_read_status = display_app->state(id, &abi4_data.display_state);
    return REP_OK;
}

/* Mode 9: an application of the motion service (section 12.9) that uses
 * only its table: arguments and limits at start, samples and latest() in
 * on_event, a close on request, closed subscription at stop. */
static const rep_motion_service_v1_t *motion_app;
static rep_event_v4_t motion_events[8];
static uint32_t motion_event_count;
static int32_t motion_latest_status;
static bool motion_close_next; /* close the subscription in the next event */
static uint32_t motion_demand_calls;

static void motion_demand_changed(void)
{
    assert(mock_critical_depth == 0); /* it notifies the sampler task */
    motion_demand_calls++;
}

static int32_t motion_start(uint32_t id)
{
    const void *table = NULL;
    abi4_data.info.struct_size = sizeof(abi4_data.info);
    assert(abi4_core->service_info(id, REP_SVC_MOTION, &abi4_data.info) == REP_OK);
    assert(abi4_data.info.state == REP_SVC_PRESENT && abi4_data.info.major_max == 1);
    assert(abi4_data.info.features[0] == (REP_MOTION_F_ACCEL | REP_MOTION_F_GYRO));
    assert(abi4_core->service_get(id, REP_SVC_MOTION, 1, 1, &table) == REP_ERR_UNSUPPORTED);
    assert(abi4_core->service_get(id, REP_SVC_MOTION, 1, 0, &table) == REP_OK && table != NULL);
    motion_app = table;
    const rep_motion_service_v1_t *m = motion_app;
    assert(m->header.service == REP_SVC_MOTION && m->header.major == 1 && m->header.minor == 0);
    assert(m->header.struct_size == sizeof(*m));
    rep_motion_info_t *info = &abi4_data.motion_info;
    memset(info, 0xA5, sizeof(*info));
    info->struct_size = sizeof(*info);
    assert(m->describe(id, info) == REP_OK);
    assert(info->sensors == (REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO));
    assert(info->period_min_us == 20000 && info->period_max_us == 1000000);
    assert(info->accel_range_mg == 8000 && info->gyro_range_dps == 512 && info->reserved == 0);
    assert(m->describe(id + 1, info) == REP_ERR_INVALID);
    assert(m->describe(id, NULL) == REP_ERR_INVALID);
    info->struct_size = 8;
    assert(m->describe(id, info) == REP_ERR_INVALID);
    rep_motion_sample_t *latest = &abi4_data.motion_latest;
    memset(latest, 0xA5, sizeof(*latest));
    latest->struct_size = sizeof(*latest);
    assert(m->latest(id, latest) == REP_ERR_UNAVAILABLE);
    assert(latest->struct_size == sizeof(*latest) && latest->flags == 0 && latest->sequence == 0);
    assert(latest->sampled_us == 0 && latest->reserved == 0);
    assert(m->latest(id + 1, latest) == REP_ERR_INVALID);
    rep_handle_t *subs = abi4_data.motion_subs;
    subs[0] = 9;
    assert(m->subscribe(id, 0, 100000, &subs[0]) == REP_ERR_INVALID && subs[0] == 0);
    assert(m->subscribe(id, 4, 100000, &subs[0]) == REP_ERR_INVALID && subs[0] == 0);
    assert(m->subscribe(id, REP_MOTION_SENSOR_ACCEL, 0, &subs[0]) == REP_ERR_INVALID);
    assert(m->subscribe(id, REP_MOTION_SENSOR_ACCEL, 100000, NULL) == REP_ERR_INVALID);
    assert(m->subscribe(id + 1, REP_MOTION_SENSOR_ACCEL, 100000, &subs[0]) == REP_ERR_INVALID);
    assert(m->subscribe(id, REP_MOTION_SENSOR_ACCEL, 100000, (rep_handle_t *)(void *)((char *)abi4_data.words + 2)) ==
           REP_ERR_INVALID);
    assert(roundie_elf_sub_count(REP_SVC_MOTION, 1) == 0);
    uint32_t period = 1;
    assert(roundie_elf_motion4_demand(&period) == 0 && period == 0);
    uint32_t calls = motion_demand_calls;
    /* Below the minimum: granted the minimum; the sampler is told. */
    assert(m->subscribe(id, REP_MOTION_SENSOR_ACCEL, 1, &subs[0]) == REP_OK && subs[0] != 0);
    assert(motion_demand_calls == calls + 1);
    assert(roundie_elf_motion4_demand(&period) == REP_MOTION_SENSOR_ACCEL && period == 20000);
    subs[1] = 9;
    assert(m->subscribe(id, REP_MOTION_SENSOR_GYRO, 100000, &subs[1]) == REP_ERR_BUSY && subs[1] == 0);
    assert(motion_demand_calls == calls + 1);
    return REP_OK;
}

static int32_t motion_event(uint32_t id, const rep_event_v4_t *event)
{
    if (event->service != REP_SVC_MOTION) {
        return REP_OK;
    }
    assert(event->kind == REP_MOTION_EVENT_SAMPLE && event->handle == abi4_data.motion_subs[0]);
    assert(event->payload_length == sizeof(rep_motion_sample_event_t));
    assert(motion_event_count < 8U);
    motion_events[motion_event_count] = *event;
    motion_event_count++;
    abi4_data.motion_latest.struct_size = sizeof(abi4_data.motion_latest);
    motion_latest_status = motion_app->latest(id, &abi4_data.motion_latest);
    if (motion_close_next) {
        motion_close_next = false;
        assert(abi4_core->handle_close(id, abi4_data.motion_subs[0]) == REP_OK);
        abi4_data.motion_latest.struct_size = sizeof(abi4_data.motion_latest);
        assert(motion_app->latest(id, &abi4_data.motion_latest) == REP_ERR_UNAVAILABLE);
        /* The slot is free again for this instance. */
        assert(motion_app->subscribe(id, REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO, 50000,
                                     &abi4_data.motion_subs[0]) == REP_OK);
    }
    return REP_OK;
}

/* ABI 4 audio_out through the manager (mode 10); the mocked roundie_audio
 * plays the audio task. */
static const rep_audio_out_service_v1_t *audio_app;
static rep_event_v4_t audio_events[16];
static uint32_t audio_event_count;
static uint32_t audio_session_count;
enum { AUDIO_ACT_NONE, AUDIO_ACT_FINISH, AUDIO_ACT_CLOSE, AUDIO_ACT_OPEN };
static int audio_action;

static rep_audio_out_end_t audio_end_payload(uint32_t index)
{
    rep_audio_out_end_t end;
    assert(audio_events[index].payload_length == sizeof(end));
    memcpy(&end, audio_events[index].data, sizeof(end));
    return end;
}

static void audio_open_session(uint32_t id)
{
    assert(audio_session_count < 6U);
    rep_handle_t *session = &abi4_data.audio_sessions[audio_session_count];
    assert(audio_app->open(id, 16000, 1, 80, session) == REP_OK && *session != 0);
    audio_session_count++;
}

static int32_t audio_start(uint32_t id)
{
    const void *table = NULL;
    abi4_data.info.struct_size = sizeof(abi4_data.info);
    assert(abi4_core->service_info(id, REP_SVC_AUDIO_OUT, &abi4_data.info) == REP_OK);
    assert(abi4_data.info.state == REP_SVC_PRESENT && abi4_data.info.major_max == 1);
    assert(abi4_data.info.features[0] == REP_AUDIO_OUT_F_PCM16);
    assert(abi4_core->service_get(id, REP_SVC_AUDIO_OUT, 1, 0, &table) == REP_OK && table != NULL);
    audio_app = table;
    const rep_audio_out_service_v1_t *a = audio_app;
    assert(a->header.service == REP_SVC_AUDIO_OUT && a->header.struct_size == sizeof(*a));
    rep_audio_out_info_t *info = &abi4_data.audio_info;
    memset(info, 0xA5, sizeof(*info));
    info->struct_size = sizeof(*info);
    assert(a->describe(id, info) == REP_OK);
    assert(info->rates == 0x1F && info->channels_max == 2 && info->chunk_frames == REP_AUDIO_OUT_CHUNK_FRAMES);
    assert(info->prebuffer_ms == ROUNDIE_AUDIO_PREBUFFER_MS && info->buffer_bytes == ROUNDIE_AUDIO_RING_BYTES);
    assert(a->describe(id + 1, info) == REP_ERR_INVALID);

    /* Arguments. */
    rep_handle_t *session = &abi4_data.audio_sessions[0];
    *session = 9;
    assert(a->open(id, 44100, 1, 50, session) == REP_ERR_INVALID && *session == 0);
    assert(a->open(id, 16000, 0, 50, session) == REP_ERR_INVALID);
    assert(a->open(id, 16000, 3, 50, session) == REP_ERR_INVALID);
    assert(a->open(id, 16000, 1, 101, session) == REP_ERR_INVALID);
    assert(a->open(id, 16000, 1, 50, NULL) == REP_ERR_INVALID);
    assert(a->open(id + 1, 16000, 1, 50, session) == REP_ERR_INVALID);
    assert(mock_audio.opens == 0);
    /* A system sound holds the speaker. */
    mock_audio.busy = true;
    assert(a->open(id, 16000, 1, 50, session) == REP_ERR_BUSY && *session == 0);
    mock_audio.busy = false;
    /* The output failed. */
    mock_audio.ready = false;
    assert(a->open(id, 16000, 1, 50, session) == REP_ERR_UNAVAILABLE);
    mock_audio.ready = true;
    /* The microphones record at another rate: one I2S clock. */
    mock_capture.handle = 77;
    mock_capture.rate = 8000;
    assert(a->open(id, 16000, 1, 50, session) == REP_ERR_BUSY && *session == 0);
    mock_capture.handle = 0;
    assert(a->subscribe(id, 2, 0, &abi4_data.audio_sub) == REP_ERR_INVALID);
    assert(a->subscribe(id, REP_AUDIO_OUT_TOPIC_STATE, 1, &abi4_data.audio_sub) == REP_ERR_INVALID);
    assert(a->subscribe(id, REP_AUDIO_OUT_TOPIC_STATE, 0, &abi4_data.audio_sub) == REP_OK);

    /* A session: writes copy whole frames; one session in the device. */
    audio_open_session(id);
    assert(mock_audio.client != NULL && mock_audio.context != 0 && mock_audio.owner == id);
    assert(mock_audio.rate == 16000 && mock_audio.channels == 1);
    rep_handle_t *second = &abi4_data.audio_sessions[1];
    assert(a->open(id, 16000, 1, 50, second) == REP_ERR_BUSY && *second == 0);
    int16_t *pcm = abi4_data.audio_pcm;
    for (uint32_t i = 0; i < 32U; i++) {
        pcm[i] = (int16_t)(i * 100);
    }
    assert(a->write(id, *session, pcm, 0) == 0);
    assert(a->write(id, *session, NULL, 8) == REP_ERR_INVALID);
    assert(a->write(id, *session, (const void *)(uintptr_t)64, 8) == REP_ERR_INVALID); /* not the app's */
    assert(a->write(id, *session + 1, pcm, 8) == REP_ERR_STALE);
    assert(a->write(id, *session, pcm, 63) == 62);
    rep_audio_out_state_t *state = &abi4_data.audio_state;
    state->struct_size = sizeof(*state);
    assert(a->state(id, *session, state) == REP_OK);
    assert(state->phase == REP_AUDIO_OUT_PLAYING && state->buffered_bytes == 62);
    assert(state->writable_bytes == ROUNDIE_AUDIO_RING_BYTES - 62 && state->underruns == 0);
    return REP_OK;
}

static int32_t audio_event(uint32_t id, const rep_event_v4_t *event)
{
    if (event->service != REP_SVC_AUDIO_OUT) {
        return REP_OK;
    }
    assert(audio_event_count < 16U);
    audio_events[audio_event_count] = *event;
    audio_event_count++;
    const rep_audio_out_service_v1_t *a = audio_app;
    rep_handle_t current = abi4_data.audio_sessions[audio_session_count - 1U];
    if (event->kind == REP_EVENT_COMPLETED) {
        /* A session's own (after a resume, an older one than the current). */
        rep_handle_t ended = event->handle;
        bool known = false;
        for (uint32_t i = 0; i < audio_session_count; i++) {
            known = known || abi4_data.audio_sessions[i] == ended;
        }
        assert(known && (event->flags & REP_EVENT_F_TERMINAL) != 0);
        /* Ended: no more writes; the handle stays until closed. */
        assert(a->write(id, ended, abi4_data.audio_pcm, 8) == REP_ERR_UNAVAILABLE);
        abi4_data.audio_state.struct_size = sizeof(abi4_data.audio_state);
        assert(a->state(id, ended, &abi4_data.audio_state) == REP_ERR_UNAVAILABLE);
        assert(abi4_data.audio_state.phase == 0);
        assert(a->finish(id, ended) == REP_ERR_UNAVAILABLE);
        assert(abi4_core->handle_close(id, ended) == REP_OK);
    } else {
        assert(event->kind == REP_AUDIO_OUT_EVENT_STATE && event->handle == abi4_data.audio_sub);
        assert(event->payload_length == sizeof(rep_audio_out_state_event_t));
    }
    if (audio_action == AUDIO_ACT_FINISH) {
        assert(a->finish(id, current) == REP_OK);
        assert(a->finish(id, current) == REP_OK); /* again: nothing more */
        assert(a->write(id, current, abi4_data.audio_pcm, 8) == REP_ERR_INVALID);
        abi4_data.audio_state.struct_size = sizeof(abi4_data.audio_state);
        assert(a->state(id, current, &abi4_data.audio_state) == REP_OK);
        assert(abi4_data.audio_state.phase == REP_AUDIO_OUT_DRAINING);
        assert(abi4_data.audio_state.writable_bytes == 0);
    } else if (audio_action == AUDIO_ACT_CLOSE) {
        assert(abi4_core->handle_close(id, current) == REP_OK);
        /* The speaker is free once the audio task ended the stream. */
        rep_handle_t *next = &abi4_data.audio_sessions[audio_session_count];
        assert(a->open(id, 16000, 1, 50, next) == REP_ERR_BUSY && *next == 0);
    } else if (audio_action == AUDIO_ACT_OPEN) {
        audio_open_session(id);
    }
    audio_action = AUDIO_ACT_NONE;
    return REP_OK;
}

/* ABI 4 audio_in through the manager (mode 11); mock_capture plays the
 * capture task. input_denied: the manifest lacks MIC, service_get refuses. */
static const rep_audio_in_service_v1_t *input_app;
static rep_event_v4_t input_events[16];
static uint32_t input_event_count;
static uint32_t input_session_count;
static bool input_denied;
enum { INPUT_ACT_NONE, INPUT_ACT_CLOSE, INPUT_ACT_OPEN };
static int input_action;

static void input_open_session(uint32_t id)
{
    assert(input_session_count < 6U);
    rep_handle_t *session = &abi4_data.input_sessions[input_session_count];
    assert(input_app->open(id, 16000, 2, 0, session) == REP_OK && *session != 0);
    input_session_count++;
}

static int32_t input_start(uint32_t id)
{
    const void *table = NULL;
    abi4_data.info.struct_size = sizeof(abi4_data.info);
    assert(abi4_core->service_info(id, REP_SVC_AUDIO_IN, &abi4_data.info) == REP_OK);
    assert(abi4_data.info.state == REP_SVC_PRESENT && abi4_data.info.major_max == 1);
    assert(abi4_data.info.features[0] == (REP_AUDIO_IN_F_PCM16 | REP_AUDIO_IN_F_DUPLEX));
    if (input_denied) {
        assert(abi4_data.info.permission == REP_PERM_NOT_DECLARED);
        assert(abi4_core->service_get(id, REP_SVC_AUDIO_IN, 1, 0, &table) == REP_ERR_DENIED && table == NULL);
        return REP_OK;
    }
    assert(abi4_data.info.permission == REP_PERM_GRANTED);
    assert(abi4_core->service_get(id, REP_SVC_AUDIO_IN, 1, 0, &table) == REP_OK && table != NULL);
    input_app = table;
    const rep_audio_in_service_v1_t *a = input_app;
    assert(a->header.service == REP_SVC_AUDIO_IN && a->header.struct_size == sizeof(*a));
    rep_audio_in_info_t *info = &abi4_data.input_info;
    memset(info, 0xA5, sizeof(*info));
    info->struct_size = sizeof(*info);
    assert(a->describe(id, info) == REP_OK);
    assert(info->rates == 0x1F && info->channels_max == 2 && info->microphones == 2);
    assert(info->buffer_bytes == ROUNDIE_AUDIO_CAPTURE_RING_BYTES);
    assert(info->warmup_ms == ROUNDIE_AUDIO_CAPTURE_WARMUP_MS && info->reserved0 == 0);
    assert(info->chunk_frames == REP_AUDIO_IN_CHUNK_FRAMES);
    assert(a->describe(id + 1, info) == REP_ERR_INVALID);

    /* Arguments. */
    rep_handle_t *session = &abi4_data.input_sessions[0];
    *session = 9;
    assert(a->open(id, 44100, 1, 0, session) == REP_ERR_INVALID && *session == 0);
    assert(a->open(id, 16000, 0, 0, session) == REP_ERR_INVALID);
    assert(a->open(id, 16000, 3, 0, session) == REP_ERR_INVALID);
    assert(a->open(id, 16000, 1, 1, session) == REP_ERR_INVALID);
    assert(a->open(id, 16000, 1, 0, NULL) == REP_ERR_INVALID);
    assert(a->open(id + 1, 16000, 1, 0, session) == REP_ERR_INVALID);
    assert(mock_capture.opens == 0);
    /* Another capture, or the speaker at another rate. */
    mock_capture.busy = true;
    assert(a->open(id, 16000, 1, 0, session) == REP_ERR_BUSY && *session == 0);
    mock_capture.busy = false;
    mock_audio.handle = 77;
    mock_audio.rate = 8000;
    assert(a->open(id, 16000, 1, 0, session) == REP_ERR_BUSY && *session == 0);
    mock_audio.handle = 0;
    /* The input is gone. */
    mock_capture.ready = false;
    assert(a->open(id, 16000, 1, 0, session) == REP_ERR_UNAVAILABLE);
    mock_capture.ready = true;
    assert(a->subscribe(id, 2, 0, &abi4_data.input_sub) == REP_ERR_INVALID);
    assert(a->subscribe(id, REP_AUDIO_IN_TOPIC_LEVEL, 1, &abi4_data.input_sub) == REP_ERR_INVALID);
    assert(a->subscribe(id, REP_AUDIO_IN_TOPIC_LEVEL, 0, &abi4_data.input_sub) == REP_OK);

    /* A session: one in the device; read copies whole frames, never blocks. */
    input_open_session(id);
    assert(mock_capture.client != NULL && mock_capture.context != 0 && mock_capture.owner == id);
    assert(mock_capture.rate == 16000 && mock_capture.channels == 2);
    rep_handle_t *second = &abi4_data.input_sessions[1];
    assert(a->open(id, 16000, 1, 0, second) == REP_ERR_BUSY && *second == 0);
    int16_t *pcm = abi4_data.input_pcm;
    rep_audio_in_state_t *state = &abi4_data.input_state;
    state->struct_size = sizeof(*state);
    assert(a->state(id, *session, state) == REP_OK);
    assert(state->phase == REP_AUDIO_IN_STARTING && state->buffered_bytes == 0 && state->frames == 0);
    assert(a->read(id, *session, pcm, sizeof(abi4_data.input_pcm)) == 0);
    mock_capture.buffered = 40;
    mock_capture.frames = 256;
    mock_capture.overruns = 1;
    mock_capture.running = true;
    assert(a->read(id, *session, pcm, 0) == 0);
    assert(a->read(id, *session, NULL, 8) == REP_ERR_INVALID);
    assert(a->read(id, *session, (void *)(uintptr_t)64, 8) == REP_ERR_INVALID); /* not the app's */
    assert(a->read(id, *session + 1, pcm, 8) == REP_ERR_STALE);
    assert(a->read(id, *session, pcm, 23) == 20 && pcm[0] == 1000 && pcm[9] == 1009);
    assert(a->state(id, *session, state) == REP_OK);
    assert(state->phase == REP_AUDIO_IN_RECORDING && state->buffered_bytes == 20);
    assert(state->overruns == 1 && state->frames == 256 && state->peak[0] == 1200 && state->peak[1] == 34);
    assert(state->reserved0 == 0);
    return REP_OK;
}

static int32_t input_event(uint32_t id, const rep_event_v4_t *event)
{
    if (event->service != REP_SVC_AUDIO_IN) {
        return REP_OK;
    }
    assert(input_event_count < 16U);
    input_events[input_event_count] = *event;
    input_event_count++;
    const rep_audio_in_service_v1_t *a = input_app;
    rep_handle_t current = abi4_data.input_sessions[input_session_count - 1U];
    if (event->kind == REP_EVENT_COMPLETED) {
        rep_handle_t ended = event->handle;
        bool known = false;
        for (uint32_t i = 0; i < input_session_count; i++) {
            known = known || abi4_data.input_sessions[i] == ended;
        }
        assert(known && (event->flags & REP_EVENT_F_TERMINAL) != 0);
        /* Ended: nothing to read; the handle stays until closed. */
        assert(a->read(id, ended, abi4_data.input_pcm, 8) == REP_ERR_UNAVAILABLE);
        abi4_data.input_state.struct_size = sizeof(abi4_data.input_state);
        assert(a->state(id, ended, &abi4_data.input_state) == REP_ERR_UNAVAILABLE);
        assert(abi4_data.input_state.phase == 0);
        assert(abi4_core->handle_close(id, ended) == REP_OK);
    } else {
        assert(event->kind == REP_AUDIO_IN_EVENT_LEVEL && event->handle == abi4_data.input_sub);
        assert(event->payload_length == sizeof(rep_audio_in_level_event_t));
    }
    if (input_action == INPUT_ACT_CLOSE) {
        assert(abi4_core->handle_close(id, current) == REP_OK);
        /* The microphones are free once the capture task ended the session. */
        rep_handle_t *next = &abi4_data.input_sessions[input_session_count];
        assert(a->open(id, 16000, 1, 0, next) == REP_ERR_BUSY && *next == 0);
    } else if (input_action == INPUT_ACT_OPEN) {
        input_open_session(id);
    }
    input_action = INPUT_ACT_NONE;
    return REP_OK;
}

static int32_t abi4_init(const rep_context_v4_t *context)
{
    const rep_core_v1_t *core = abi4_core;
    uint32_t id = context->instance;
    abi4_calls[0]++;
    assert(context->abi == REP4_ABI && context->struct_size == sizeof(*context));
    if (abi4_mode == 1) {
        assert(core->alloc(id, 32, &abi4_data.kept) == REP_OK);
        return -5; /* destroy runs; the system frees the allocation */
    }
    if (abi4_mode == 3) {
        assert(core->handle_close(id, abi4_previous[0]) == REP_ERR_STALE);
        abi4_data.handle.struct_size = sizeof(abi4_data.handle);
        assert(core->handle_status(id, abi4_previous[1], &abi4_data.handle) == REP_ERR_STALE);
        return REP_OK;
    }
    /* Caller and pointer rules (section 4.4): the callback's own stack is a valid
       buffer for the call; memory above the callback (the system's frames) is not. */
    const void *local = NULL;
    char local_text[4] = {'a', 'b', 'c', 'd'};
    assert(core->service_get(id + 1, REP_SVC_CORE, 1, 0, &abi4_data.table) == REP_ERR_INVALID);
    assert(core->service_get(id, REP_SVC_CORE, 1, 0, &local) == REP_OK && local == core);
    assert(core->service_get(id, REP_SVC_CORE, 1, 0, abi4_foreign) == REP_ERR_INVALID);
    assert(core->service_get(id, REP_SVC_CORE, 1, 0, NULL) == REP_ERR_INVALID);
    assert(core->service_get(id, REP_SVC_CORE, 1, 0,
                             (const void **)(void *)((char *)abi4_data.words + 2)) == REP_ERR_INVALID);
    /* Access (section 3.3): the core table is the only contract implemented. */
    assert(core->service_get(id, REP_SVC_CORE, 1, 0, &abi4_data.table) == REP_OK);
    assert(abi4_data.table == core);
    assert(core->service_get(id, REP_SVC_CORE, 2, 0, &abi4_data.table) == REP_ERR_UNSUPPORTED);
    assert(abi4_data.table == NULL);
    assert(core->service_get(id, REP_SVC_CORE, 1, 1, &abi4_data.table) == REP_ERR_UNSUPPORTED);
    assert(core->service_get(id, REP_SVC_TIME, 1, 0, &abi4_data.table) == REP_ERR_UNSUPPORTED);
    abi4_data.info.struct_size = sizeof(abi4_data.info);
    assert(core->service_info(id, REP_SVC_CORE, &abi4_data.info) == REP_OK);
    assert(abi4_data.info.state == REP_SVC_PRESENT && abi4_data.info.major_max == 1);
    abi4_data.limits.struct_size = sizeof(abi4_data.limits);
    assert(core->limits(id, &abi4_data.limits) == REP_OK);
    assert(abi4_data.limits.timer_quota >= 4 && abi4_data.limits.timer_min_period_us <= 50000);
    assert(abi4_data.limits.heap_quota_bytes >= 1024 && abi4_data.limits.alloc_alignment >= 4);
    assert(abi4_data.limits.callback_budget_us != 0 && abi4_data.limits.reserved[0] == 0);
    rep_limits_t on_stack = {.struct_size = sizeof(on_stack)};
    assert(core->limits(id, &on_stack) == REP_OK && on_stack.timer_quota == abi4_data.limits.timer_quota);
    abi4_data.system.struct_size = sizeof(abi4_data.system);
    assert(core->system_info(id, &abi4_data.system) == REP_OK);
    assert(abi4_data.system.abi == REP4_ABI && strcmp(abi4_data.system.firmware_version, "test-4.0") == 0);
    assert(strcmp(abi4_data.system.locale, "en") == 0);
    memcpy(abi4_data.text, "hello", 5);
    unsigned lines_before = app_lines;
    assert(core->log(id, REP_LOG_INFO, abi4_data.text + 1, 4) == REP_OK); /* unaligned text is fine */
    assert(core->log(id, REP_LOG_INFO, local_text, sizeof(local_text)) == REP_OK);
    assert(app_lines == lines_before); /* queued, not written: section 11 "Blocking" */
    assert(core->log(id, REP_LOG_DEBUG + 1, abi4_data.text, 5) == REP_ERR_INVALID);
    assert(core->log(id, REP_LOG_INFO, abi4_data.text, REP_LOG_MAX_BYTES + 1) == REP_ERR_INVALID);
    assert(core->monotonic_us(id, &abi4_data.now) == REP_OK && abi4_data.now != 0);
    /* SDK allocations: quota, alignment, ownership, use as an output. */
    assert(core->alloc(id, 0, &abi4_data.memory) == REP_ERR_INVALID);
    const uint32_t quota = abi4_data.limits.heap_quota_bytes;
    const uint32_t alignment = abi4_data.limits.alloc_alignment;
    assert(core->alloc(id, quota + 1U, &abi4_data.memory) == REP_ERR_LIMIT);
    assert(abi4_data.memory == NULL);
    /* No count limit: small blocks are refused only when the byte quota is spent. */
    void *blocks[512];
    uint32_t count = 0;
    while (core->alloc(id, 8, &blocks[count]) == REP_OK) {
        assert(((uintptr_t)blocks[count] & (alignment - 1U)) == 0);
        count++;
        assert(count < sizeof(blocks) / sizeof(blocks[0]));
    }
    assert(count > 8 && blocks[count] == NULL);
    assert(count * 8U < quota); /* bookkeeping is charged to the quota */
    for (uint32_t i = 0; i < count; i++) {
        assert(core->release(id, blocks[i]) == REP_OK);
    }
    assert(core->alloc(id, 64, &abi4_data.memory) == REP_OK);
    assert(((uintptr_t)abi4_data.memory & (alignment - 1U)) == 0);
    assert(core->service_get(id, REP_SVC_CORE, 1, 0, (const void **)abi4_data.memory) == REP_OK);
    assert(core->release(id, abi4_data.memory) == REP_OK);
    assert(core->release(id, abi4_data.memory) == REP_ERR_STALE);
    assert(core->release(id, NULL) == REP_ERR_INVALID);
    assert(core->alloc(id, 64, &abi4_data.memory) == REP_OK);
    assert(core->alloc(id, 32, &abi4_data.kept) == REP_OK); /* never released by the app */
    return REP_OK;
}

static int32_t abi4_start(const rep_context_v4_t *context)
{
    const rep_core_v1_t *core = abi4_core;
    uint32_t id = context->instance;
    rep_handle_t *timers = abi4_data.timers;
    abi4_calls[1]++;
    if (abi4_mode == 12) {
        return REP_OK; /* optional callbacks absent: nothing to start */
    }
    const uint32_t min_period = abi4_data.limits.timer_min_period_us;
    if (abi4_mode == 6) {
        return storage_start(id);
    }
    if (abi4_mode == 7) {
        return power_start(id);
    }
    if (abi4_mode == 8) {
        return display_start(id);
    }
    if (abi4_mode == 9) {
        return motion_start(id);
    }
    if (abi4_mode == 10) {
        return audio_start(id);
    }
    if (abi4_mode == 11) {
        return input_start(id);
    }
    if (abi4_mode == 4 || abi4_mode == 5) {
        for (uint32_t i = 0; i < ABI4_OPS; i++) {
            assert(roundie_elf_op_submit(id, ABI4_TEST_SERVICE, &abi4_data.ops[i], &abi4_data.tokens[i]) == REP_OK);
            assert(abi4_data.tokens[i] < ABI4_TOKENS);
        }
        if (abi4_mode == 4) {
            assert(roundie_elf_hold_acquire(id));
            assert(!roundie_elf_hold_acquire(id + 1U));
            /* Section 8.3: detached submission only during teardown. */
            uint32_t early = 1;
            assert(roundie_elf_op_submit_detached(id, ABI4_TEST_SERVICE, &early) == REP_ERR_STOPPING && early == 0);
        }
        return REP_OK;
    }
    if (abi4_mode == 3) {
        assert(core->timer_start(id, 60000, 0, &timers[0]) == REP_OK);
        return REP_OK;
    }
    assert(core->timer_start(id, min_period - 1U, 0, &timers[0]) == REP_ERR_INVALID);
    assert(timers[0] == 0);
    assert(core->timer_start(id, 100000, 0x2, &timers[0]) == REP_ERR_INVALID);
    assert(core->timer_start(id, 100000, 0, &timers[0]) == REP_OK && timers[0] != 0);
    assert(core->timer_start(id, 200000, REP_TIMER_F_ONE_SHOT, &timers[1]) == REP_OK);
    /* Fill the reported quota; handles may live on the callback stack. */
    rep_handle_t extra[16];
    uint32_t started = 0;
    while (core->timer_start(id, 50000, 0, &extra[started]) == REP_OK) {
        started++;
        assert(started < sizeof(extra) / sizeof(extra[0]));
    }
    assert(started + 2U == abi4_data.limits.timer_quota && extra[started] == 0);
    timers[2] = extra[0];
    for (uint32_t i = 0; i < started; i++) {
        assert(core->handle_close(id, extra[i]) == REP_OK);
    }
    assert(core->handle_close(id, timers[2]) == REP_OK); /* idempotent on the tombstone */
    /* timer_set re-arms without a new handle; rejections change nothing. */
    assert(core->timer_set(id, timers[1], 200000, REP_TIMER_F_ONE_SHOT) == REP_OK);
    assert(core->timer_set(id + 1, timers[1], 200000, 0) == REP_ERR_INVALID);
    assert(core->timer_set(id, timers[1], min_period - 1U, 0) == REP_ERR_INVALID);
    assert(core->timer_set(id, timers[1], 200000, 0x2) == REP_ERR_INVALID);
    assert(core->timer_set(id, timers[2], 200000, 0) == REP_ERR_STALE);
    abi4_data.handle.struct_size = sizeof(abi4_data.handle);
    assert(core->handle_status(id, timers[2], &abi4_data.handle) == REP_OK);
    assert(abi4_data.handle.state == REP_HANDLE_CLOSED && abi4_data.handle.service == REP_SVC_CORE);
    assert(core->handle_status(id, timers[0], &abi4_data.handle) == REP_OK);
    assert(abi4_data.handle.state == REP_HANDLE_OPEN);
    assert(core->handle_close(id + 1, timers[0]) == REP_ERR_INVALID);
    return REP_OK;
}

static int32_t abi4_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    abi4_calls[2]++;
    if (abi4_mode == 6) {
        return storage_event(context->instance, event);
    }
    if (abi4_mode == 7) {
        return power_event(context->instance, event);
    }
    if (abi4_mode == 8) {
        return display_event(context->instance, event);
    }
    if (abi4_mode == 9) {
        return motion_event(context->instance, event);
    }
    if (abi4_mode == 10) {
        return audio_event(context->instance, event);
    }
    if (abi4_mode == 11) {
        return input_event(context->instance, event);
    }
    if (abi4_mode == 4 || abi4_mode == 5) {
        assert(event->kind == REP_EVENT_COMPLETED && event->service == ABI4_TEST_SERVICE);
        uint32_t token = 0;
        bool finished = false;
        assert(roundie_elf_op_find(context->instance, ABI4_TEST_SERVICE, event->handle, &token, &finished) == REP_OK);
        assert(finished && token != 0);
        mock_clock += abi4_event_cost_us;
        if (abi4_control_in_event) {
            abi4_control_in_event = false;
            assert(roundie_elf_control(context->instance, ROUNDIE_ELF_SUSPEND) == ESP_OK);
        }
        if ((token & 1U) == 0) {
            assert(abi4_core->handle_close(context->instance, event->handle) == REP_OK);
            assert(abi4_released[token] == 1);
        }
        return REP_OK;
    }
    assert(abi4_data.event_count < sizeof(abi4_data.events) / sizeof(abi4_data.events[0]));
    abi4_data.events[abi4_data.event_count] = *event;
    abi4_data.event_count++;
    if (abi4_mode == 3) {
        return -5;
    }
    if (event->handle == abi4_data.timers[1]) {
        /* A fired one-shot stays open until the application closes it. */
        abi4_data.handle.struct_size = sizeof(abi4_data.handle);
        assert(abi4_core->handle_status(context->instance, event->handle, &abi4_data.handle) == REP_OK);
        assert(abi4_data.handle.state == REP_HANDLE_OPEN);
        /* Disarming keeps the handle open; the system closes it at stop. */
        assert(abi4_core->timer_set(context->instance, event->handle, 0, 0) == REP_OK);
    }
    return REP_OK;
}

static int32_t abi4_suspend(const rep_context_v4_t *context)
{
    abi4_calls[3]++;
    if (abi4_mode == 10 || abi4_mode == 11) {
        return REP_OK; /* suspended repeatedly: no timers */
    }
    /* Comes due while suspended: fires once with F_GAP at resume. */
    assert(abi4_core->timer_start(context->instance, 100000, REP_TIMER_F_ONE_SHOT, &abi4_data.timers[4]) ==
           REP_OK);
    return REP_OK;
}

static int32_t abi4_resume(const rep_context_v4_t *context)
{
    abi4_calls[4]++;
    if (abi4_mode == 10) {
        /* Resources may be acquired again after RESUME. */
        if (audio_action == AUDIO_ACT_OPEN) {
            audio_open_session(context->instance);
            audio_action = AUDIO_ACT_NONE;
        }
        return REP_OK;
    }
    if (abi4_mode == 11) {
        if (input_action == INPUT_ACT_OPEN) {
            input_open_session(context->instance);
            input_action = INPUT_ACT_NONE;
        }
        return REP_OK;
    }
    /* Resources may be acquired again after RESUME. */
    assert(abi4_core->timer_start(context->instance, 300000, REP_TIMER_F_ONE_SHOT, &abi4_data.timers[5]) ==
           REP_OK);
    return REP_OK;
}

static int32_t abi4_stop(const rep_context_v4_t *context)
{
    const rep_core_v1_t *core = abi4_core;
    uint32_t id = context->instance;
    abi4_calls[5]++;
    if (abi4_mode == 6) {
        storage_teardown(id, false);
        return REP_OK;
    }
    if (abi4_mode == 10) {
        /* The session's handle is closed before on_stop. */
        rep_handle_t current = abi4_data.audio_sessions[audio_session_count - 1U];
        assert(audio_app->write(id, current, abi4_data.audio_pcm, 8) == REP_ERR_STALE);
        rep_handle_t *next = &abi4_data.audio_sessions[audio_session_count];
        /* Refused before the speaker is touched: no stream opened. */
        uint32_t opens = mock_audio.opens;
        assert(audio_app->open(id, 16000, 1, 50, next) == REP_ERR_STOPPING && *next == 0);
        assert(mock_audio.opens == opens);
        return REP_OK;
    }
    if (abi4_mode == 11 && input_denied) {
        return REP_OK;
    }
    if (abi4_mode == 11) {
        /* The session's handle is closed before on_stop. */
        rep_handle_t current = abi4_data.input_sessions[input_session_count - 1U];
        assert(input_app->read(id, current, abi4_data.input_pcm, 8) == REP_ERR_STALE);
        rep_handle_t *next = &abi4_data.input_sessions[input_session_count];
        /* Refused before the microphones are touched: no capture opened. */
        uint32_t opens = mock_capture.opens;
        assert(input_app->open(id, 16000, 1, 0, next) == REP_ERR_STOPPING && *next == 0);
        assert(mock_capture.opens == opens);
        return REP_OK;
    }
    if (abi4_mode == 9) {
        abi4_data.handle.struct_size = sizeof(abi4_data.handle);
        assert(core->handle_status(id, abi4_data.motion_subs[0], &abi4_data.handle) == REP_OK);
        assert(abi4_data.handle.state == REP_HANDLE_CLOSED && abi4_data.handle.final_status == REP_ERR_STOPPING);
        assert(motion_app->subscribe(id, REP_MOTION_SENSOR_ACCEL, 100000, &abi4_data.motion_subs[1]) ==
               REP_ERR_STOPPING);
        assert(abi4_data.motion_subs[1] == 0);
        assert(roundie_elf_sub_count(REP_SVC_MOTION, 1) == 0);
        abi4_data.motion_latest.struct_size = sizeof(abi4_data.motion_latest);
        motion_latest_status = motion_app->latest(id, &abi4_data.motion_latest);
        return REP_OK;
    }
    if (abi4_mode == 8) {
        abi4_data.handle.struct_size = sizeof(abi4_data.handle);
        assert(core->handle_status(id, abi4_data.display_subs[0], &abi4_data.handle) == REP_OK);
        assert(abi4_data.handle.state == REP_HANDLE_CLOSED && abi4_data.handle.final_status == REP_ERR_STOPPING);
        assert(display_app->subscribe(id, REP_DISPLAY_TOPIC_STATE, 0, &abi4_data.display_subs[1]) ==
               REP_ERR_STOPPING);
        assert(abi4_data.display_subs[1] == 0);
        assert(roundie_elf_sub_count(REP_SVC_DISPLAY, REP_DISPLAY_TOPIC_STATE) == 0);
        abi4_data.display_state.struct_size = sizeof(abi4_data.display_state);
        display_read_status = display_app->state(id, &abi4_data.display_state);
        return REP_OK;
    }
    if (abi4_mode == 7) {
        /* Section 8.4: subscriptions closed with STOPPING, no new one; the
         * latest reading stays readable. */
        rep_handle_t *refused = &abi4_data.power_subs[REP4_SUB_SLOTS];
        if (power_plan == POWER_UNDECLARED) {
            return REP_OK;
        }
        if (power_plan == POWER_LEASE) {
            /* Section 8.4: the leases are closed, a new one is refused. */
            abi4_data.handle.struct_size = sizeof(abi4_data.handle);
            for (uint32_t i = 0; i < 2; i++) {
                assert(core->handle_status(id, abi4_data.leases[i], &abi4_data.handle) == REP_OK);
                assert(abi4_data.handle.state == REP_HANDLE_CLOSED);
            }
            assert(power_app->acquire_lease(id, REP_POWER_LEASE_KEEP_SCREEN_ON, 0, &abi4_data.leases[2]) ==
                   REP_ERR_STOPPING);
            assert(abi4_data.leases[2] == 0);
            assert(power_app->renew_lease(id, abi4_data.leases[1]) == REP_ERR_STOPPING);
            return REP_OK;
        }
        abi4_data.handle.struct_size = sizeof(abi4_data.handle);
        assert(core->handle_status(id, abi4_data.power_subs[0], &abi4_data.handle) == REP_OK);
        assert(abi4_data.handle.state == REP_HANDLE_CLOSED && abi4_data.handle.final_status == REP_ERR_STOPPING);
        assert(power_app->subscribe(id, REP_POWER_TOPIC_BATTERY, 0, refused) == REP_ERR_STOPPING && *refused == 0);
        assert(roundie_elf_sub_count(REP_SVC_POWER, REP_POWER_TOPIC_BATTERY) == 0);
        abi4_data.battery.struct_size = sizeof(abi4_data.battery);
        power_read_status = power_app->battery(id, &abi4_data.battery);
        return REP_OK;
    }
    if (abi4_mode == 4 || abi4_mode == 5) {
        rep_handle_t refused = 1;
        uint32_t token = 1;
        assert(roundie_elf_op_submit(id, ABI4_TEST_SERVICE, &refused, &token) == REP_ERR_STOPPING);
        assert(refused == 0 && token == 0 && !roundie_elf_hold_acquire(id));
        if (abi4_mode == 4) {
            /* Section 8.3: accepted without a handle; it runs after the end. */
            assert(roundie_elf_op_submit_detached(id + 1U, ABI4_TEST_SERVICE, &token) == REP_ERR_INVALID);
            assert(roundie_elf_op_submit_detached(id, ABI4_TEST_SERVICE, &abi4_data.late[0]) == REP_OK);
            assert(abi4_data.late[0] != 0 && abi4_data.late[0] < ABI4_TOKENS);
        }
        return REP_OK;
    }
    /* Section 8.4: handles are already closed and no new resource is granted;
     * reading state, closing and releasing still work. */
    abi4_data.handle.struct_size = sizeof(abi4_data.handle);
    assert(core->handle_status(id, abi4_data.timers[0], &abi4_data.handle) == REP_OK);
    assert(abi4_data.handle.state == REP_HANDLE_CLOSED && abi4_data.handle.final_status == REP_ERR_STOPPING);
    assert(core->handle_close(id, abi4_data.timers[0]) == REP_OK);
    rep_handle_t *spare = &abi4_data.timers[2];
    assert(core->timer_start(id, 100000, 0, spare) == REP_ERR_STOPPING && *spare == 0);
    assert(core->alloc(id, 16, &abi4_data.memory) == REP_ERR_STOPPING && abi4_data.memory == NULL);
    if (abi4_data.kept != NULL) {
        assert(core->release(id, abi4_data.kept) == REP_OK);
    }
    return REP_OK;
}

static int32_t abi4_destroy(const rep_context_v4_t *context)
{
    abi4_calls[6]++;
    if (abi4_mode == 6) {
        storage_teardown(context->instance, true);
    }
    if (abi4_mode == 4) {
        assert(roundie_elf_op_submit_detached(context->instance, ABI4_TEST_SERVICE, &abi4_data.late[1]) == REP_OK);
        assert(abi4_data.late[1] != 0 && abi4_data.late[1] < ABI4_TOKENS);
    }
    return REP_OK;
}

/* The descriptor and room for a later version's appended members (§4.3). */
static struct {
    rep_descriptor_v4_t descriptor;
    uint32_t tail[2];
} abi4_image = {
    {REP4_ABI, sizeof(rep_descriptor_v4_t), abi4_init, abi4_start, abi4_event,
     abi4_suspend, abi4_resume, abi4_stop, abi4_destroy},
    {0, 0},
};
static uint32_t abi4_descriptor_tail; /* bytes of tail the descriptor claims */

static const rep_descriptor_v4_t *abi4_entry(const rep_core_v1_t *core)
{
    abi4_core = core;
    abi4_image.descriptor.struct_size = abi4_mode == 2 ? 8U :
        (uint32_t)sizeof(rep_descriptor_v4_t) + abi4_descriptor_tail;
    return &abi4_image.descriptor;
}

static void abi4_relocate(esp_elf_t *elf)
{
    const uintptr_t functions[] = {(uintptr_t)abi4_entry, (uintptr_t)abi4_init, (uintptr_t)abi4_start,
        (uintptr_t)abi4_event, (uintptr_t)abi4_suspend, (uintptr_t)abi4_resume, (uintptr_t)abi4_stop,
        (uintptr_t)abi4_destroy};
    uintptr_t first = functions[0];
    uintptr_t last = first;
    for (unsigned i = 1; i < sizeof(functions) / sizeof(functions[0]); i++) {
        if (functions[i] < first) {
            first = functions[i];
        }
        if (functions[i] > last) {
            last = functions[i];
        }
    }
    elf->sec[ELF_SEC_TEXT] = (esp_elf_sec_t){first, last - first + 16, 0};
    elf->sec[ELF_SEC_RODATA] = (esp_elf_sec_t){(uintptr_t)&abi4_image, sizeof(abi4_image), 0};
    elf->sec[ELF_SEC_DATA] = (esp_elf_sec_t){(uintptr_t)&abi4_data, sizeof(abi4_data), 0};
    typedef const rep_descriptor_v4_t *(*entry_v4_t)(const rep_core_v1_t *);
    entry_v4_t entry_v4 = abi4_entry;
    memcpy(&elf->entry, &entry_v4, sizeof(entry_v4));
}

int esp_elf_relocate(esp_elf_t *elf, const uint8_t *bytes, size_t size)
{
    (void)bytes;
    (void)size;
    load_count++;
    assert(roundie_elf_crash_current_phase() == ROUNDIE_ELF_PHASE_LOAD);
    if (status.abi_version == REP4_ABI) {
        /* ABI 4 binds nothing (docs/device-services.md section 3.2). */
        assert(resolve("rep_abi_v1") == 0 && resolve("rep_abi_v2") == 0 && resolve("rep_abi_v3") == 0);
    } else {
        assert(resolve(status.abi_version == 1 ? "rep_abi_v1" :
            status.abi_version == 2 ? "rep_abi_v2" : "rep_abi_v3") ==
            (status.abi_version == 1 ? (uintptr_t)rep_abi_v1 :
             status.abi_version == 2 ? (uintptr_t)rep_abi_v2 : (uintptr_t)rep_abi_v3));
    }
    assert(resolve("malloc") == 0 && resolve("xTaskCreate") == 0 && resolve(NULL) == 0);
    assert(resolve("rep_storage_v1") == (status.abi_version == 3 ? (uintptr_t)rep_storage_v1 : 0));
    assert(resolve("rep_audio_v1") == (status.abi_version == 3 ? (uintptr_t)rep_audio_v1 : 0));
    elf->ptext = heap_caps_malloc(256, 0);
    if (elf->ptext == NULL) {
        return -12;
    }
    elf->pdata = heap_caps_malloc(128, 0);
    if (mode == 2) {
        return -22;
    }
    if (status.abi_version == REP4_ABI) {
        abi4_relocate(elf);
        return 0;
    }
#ifdef ROUNDIE_UI_INTEGRATION
    if (status.abi_version == 3) {
        extern void mock_ui_relocate(esp_elf_t *elf);
        mock_ui_relocate(elf);
        return 0;
    }
#endif
    uintptr_t first = (uintptr_t)entry < (uintptr_t)callback ? (uintptr_t)entry : (uintptr_t)callback;
    uintptr_t last = (uintptr_t)entry > (uintptr_t)callback ? (uintptr_t)entry : (uintptr_t)callback;
    elf->sec[ELF_SEC_TEXT] = (esp_elf_sec_t){first, last - first + 16, 0};
    elf->sec[ELF_SEC_RODATA] = (esp_elf_sec_t){(uintptr_t)&descriptor, sizeof(descriptor), 0};
    typedef const rep_app_descriptor_t *(*rep_entry_t)(const rep_api_t *);
    rep_entry_t address = entry;
    memcpy(&elf->entry, &address, sizeof(address));
    if (status.abi_version == 2) {
        const uintptr_t functions[] = {(uintptr_t)runtime_entry, (uintptr_t)runtime_init,
            (uintptr_t)runtime_start, (uintptr_t)runtime_event, (uintptr_t)runtime_suspend,
            (uintptr_t)runtime_resume, (uintptr_t)runtime_stop, (uintptr_t)runtime_destroy};
        first = functions[0];
        last = first;
        for (unsigned i = 1; i < sizeof(functions) / sizeof(functions[0]); i++) {
            if (functions[i] < first) {
                first = functions[i];
            }
            if (functions[i] > last) {
                last = functions[i];
            }
        }
        elf->sec[ELF_SEC_TEXT] = (esp_elf_sec_t){first, last - first + 16, 0};
        elf->sec[ELF_SEC_RODATA] = (esp_elf_sec_t){(uintptr_t)&runtime_descriptor, sizeof(runtime_descriptor), 0};
        typedef const rep_descriptor_v2_t *(*entry_v2_t)(const rep_api_v2_t *);
        entry_v2_t entry_v2 = runtime_entry;
        memcpy(&elf->entry, &entry_v2, sizeof(entry_v2));
    }
    if (mode == 7) {
        roundie_elf_set_allowed(false);
    }
    return 0;
}
void esp_elf_deinit(esp_elf_t *elf)
{
    deinit_count++;
    assert(roundie_elf_crash_current_phase() == ROUNDIE_ELF_PHASE_UNLOAD);
    heap_caps_free(elf->pdata);
    heap_caps_free(elf->ptext);
    memset(elf, 0, sizeof(*elf));
}

QueueHandle_t xQueueCreate(unsigned count, unsigned size)
{
    assert(count == 1 && size == sizeof(request_t));
    return fail_queue ? NULL : (void *)3;
}
void vQueueDelete(QueueHandle_t queue) { assert(queue == (void *)3); }
int xQueueSend(QueueHandle_t queue, const void *value, unsigned wait)
{
    (void)queue; (void)value; (void)wait;
    return !fail_send;
}
/* Section 9.4: the executor's wake signal and its waits. */
static unsigned wake_gives;
static unsigned wake_takes;
static TickType_t wake_last_ticks;
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return (void *)5; }
int xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    assert(semaphore == (void *)5);
    assert(mock_critical_depth == 0); /* never from inside a critical section */
    wake_gives++;
    return 1;
}
int xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks)
{
    assert(semaphore == (void *)5);
    wake_takes++;
    wake_last_ticks = ticks;
    return 1;
}
/* The executor's wait timer (executor.c wait_for). */
struct esp_timer {
    bool active;
};
static struct esp_timer wait_timer_fake;
static unsigned wait_timer_starts;
static uint64_t wait_timer_last_us;
esp_err_t esp_timer_create(const esp_timer_create_args_t *arguments, esp_timer_handle_t *out)
{
    assert(arguments->callback != NULL && arguments->dispatch_method == ESP_TIMER_TASK);
    *out = &wait_timer_fake;
    return ESP_OK;
}
static bool wait_timer_fails;
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us)
{
    assert(timer == &wait_timer_fake && !timer->active && mock_critical_depth == 0);
    if (wait_timer_fails) {
        return ESP_ERR_NO_MEM;
    }
    timer->active = true;
    wait_timer_starts++;
    wait_timer_last_us = timeout_us;
    return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    assert(timer == &wait_timer_fake);
    if (!timer->active) {
        return ESP_ERR_INVALID_STATE;
    }
    timer->active = false;
    return ESP_OK;
}
#ifndef ROUNDIE_UI_INTEGRATION /* the UI tests pump the GUI in their own */
void vTaskDelay(TickType_t ticks)
{
    assert(ticks == 1); /* a yield after a full batch, never a sleep */
}
#endif
TickType_t xTaskGetTickCount(void)
{
    return 0; /* executor loop timing only */
}
/* executor_once() runs the real execute() loop: the first receive delivers
 * one request, the second leaves the endless loop by longjmp. */
static bool executor_running;
static jmp_buf executor_exit;
static request_t executor_request;
static unsigned executor_receives;
int xQueueReceive(QueueHandle_t queue, void *out, unsigned wait)
{
    (void)queue; (void)wait;
    if (!executor_running) {
        abort(); /* Only executor_once() drives the executor loop on host. */
    }
    executor_receives++;
    if (executor_receives == 1U) {
        memcpy(out, &executor_request, sizeof(executor_request));
        return 1;
    }
    longjmp(executor_exit, 1);
}
/* idf/executor_stack.c is target-only (MMU, assist-debug); M9.1 tests its
 * host-visible contract: creation can fail, arming can fail closed. */
bool roundie_elf_stack_create(TaskFunction_t entry, TaskHandle_t *task)
{
    assert(entry == execute);
    *task = fail_task ? NULL : (void *)1;
    return !fail_task;
}
static bool fail_arm;
static bool sleep_after_arm; /* a light sleep right after the executor armed */
bool roundie_elf_stack_arm(void)
{
    if (sleep_after_arm) {
        roundie_elf_guard_recheck();
    }
    return !fail_arm;
}
/* M8-B: the recheck after a light sleep. */
static bool fail_recheck;
static unsigned rechecks;
bool roundie_elf_stack_recheck(uint32_t *lost)
{
    rechecks++;
    *lost = fail_recheck ? 0x01U : 0x00U;
    return !fail_recheck;
}
static unsigned wdt_adds;
static unsigned wdt_deletes;
static unsigned wdt_resets;
int esp_task_wdt_add(void *task) { (void)task; wdt_adds++; return 0; }
int esp_task_wdt_delete(void *task) { (void)task; wdt_deletes++; return 0; }
int esp_task_wdt_reset(void) { wdt_resets++; return 0; }

static unsigned char fixture[ROUNDIE_ELF_MAX_FILE];
static size_t fixture_size;

/* E5a (docs/performance-tracing.md): a loaded application's waits end by
 * the wait timer, rounded up to whole ticks as before; unloaded, without a
 * timer or when it cannot start, a tick timeout ends them. */
static void wait_tests(void)
{
    esp_timer_handle_t created = wait_timer;
    if (atomic_load(&wake) == NULL) {
        atomic_store(&wake, xSemaphoreCreateBinary());
    }
    /* A deadline shorter than the idle hint, while loaded: the timer, to
     * the microsecond. Every other wait: whole ticks, never the timer. */
    static const struct {
        uint32_t wait_us;
        bool timed;
        TickType_t ticks;
    } waits[] = {
        {ROUNDIE_ELF_WAIT_SHORT_US, false, 1U}, /* a tick, never a spin */
        {ROUNDIE_ELF_WAIT_SHORT_US + 1U, true, 1U},
        {2500U, true, 1U},
        {ROUNDIE_ELF_WAIT_IDLE_US - 1U, true, 1U},
        {ROUNDIE_ELF_WAIT_IDLE_US, false, 1U},
        {25000U, false, 3U},
        {ROUNDIE_ELF_WAIT_NONE - 1U, false, (TickType_t)((ROUNDIE_ELF_WAIT_NONE - 2U) / 10000U + 1U)},
        {ROUNDIE_ELF_WAIT_NONE, false, portMAX_DELAY}, /* E5b: until a wake */
    };
    for (size_t i = 0; i < sizeof(waits) / sizeof(waits[0]); i++) {
        wait_timer = &wait_timer_fake;
        unsigned starts = wait_timer_starts;
        wait_for(waits[i].wait_us, true);
        if (waits[i].timed) {
            assert(wait_timer_starts == starts + 1U && wait_timer_last_us == waits[i].wait_us);
            assert(wake_last_ticks == portMAX_DELAY && !wait_timer_fake.active);
            starts++;
        } else {
            assert(wait_timer_starts == starts && wake_last_ticks == waits[i].ticks);
        }
        wait_for(waits[i].wait_us, false);
        assert(wait_timer_starts == starts && wake_last_ticks == waits[i].ticks);
        wait_timer_fails = true;
        wait_for(waits[i].wait_us, true);
        wait_timer_fails = false;
        assert(wait_timer_starts == starts && wake_last_ticks == waits[i].ticks);
        wait_timer = NULL;
        wait_for(waits[i].wait_us, true);
        assert(wake_last_ticks == waits[i].ticks);
    }
    /* A wake first: the timer is stopped. A timer already fired: stop is
     * refused and the wait is over all the same. */
    wait_timer = &wait_timer_fake;
    wait_for(2500U, true);
    assert(!wait_timer_fake.active);
    wait_timer = created;
}

/* One request through execute(), the guard check included: with the guard
 * unarmed the request is cancelled and never loaded. */
static void executor_once(bool arm_fails)
{
    uint8_t *copy = heap_caps_malloc(fixture_size, 0);
    memcpy(copy, fixture, fixture_size);
    assert(roundie_elf_prepare());
    atomic_store(&input_owned, true);
    unsigned loads = load_count;
    fail_arm = arm_fails;
    executor_request = (request_t){copy, fixture_size};
    executor_receives = 0;
    executor_running = true;
    unsigned takes = wake_takes;
    unsigned adds = wdt_adds;
    unsigned deletes = wdt_deletes;
    if (atomic_load(&wake) == NULL) {
        atomic_store(&wake, xSemaphoreCreateBinary()); /* submit() creates it */
    }
    if (setjmp(executor_exit) == 0) {
        execute(NULL);
    }
    executor_running = false;
    fail_arm = false;
    assert(executor_receives == 2U);
    /* Section 9.4: each pass waits on the wake signal before polling the
     * request queue. E5b: with nothing loaded the wait has no timeout. */
    assert(wake_takes == takes + 2U && wake_last_ticks == portMAX_DELAY);
    /* P6: subscribed for the request, unsubscribed before the wait with no
     * deadline that follows it. */
    assert(wdt_adds == adds + (arm_fails ? 0U : 1U) && wdt_deletes == wdt_adds - adds + deletes && !watched);
    assert(atomic_load(&guard_state) == (arm_fails ? GUARD_FAILED : GUARD_ARMED));
    if (arm_fails) {
        assert(load_count == loads);
    } else {
        assert(load_count == loads + 1U);
    }
    assert(!roundie_elf_busy() && !roundie_elf_input_busy());
    assert(live_bytes == 0 && allocations_live == 0);
    atomic_store(&guard_state, GUARD_PENDING);
}

/* M8-B: a light sleep between arming and the next request. The request runs
 * only after a successful recheck; a failed recheck cancels it, disables
 * native applications (submit refuses) and is reported. */
static void executor_after_sleep(bool recheck_fails)
{
    uint8_t *copy = heap_caps_malloc(fixture_size, 0);
    memcpy(copy, fixture, fixture_size);
    assert(roundie_elf_prepare());
    atomic_store(&input_owned, true);
    unsigned loads = load_count;
    unsigned checks_before = rechecks;
    roundie_elf_guard_status_t before;
    roundie_elf_guard_status(&before);
    sleep_after_arm = true;
    fail_recheck = recheck_fails;
    executor_request = (request_t){copy, fixture_size};
    executor_receives = 0;
    executor_running = true;
    if (setjmp(executor_exit) == 0) {
        execute(NULL);
    }
    executor_running = false;
    sleep_after_arm = false;
    fail_recheck = false;
    assert(executor_receives == 2U);
    assert(rechecks == checks_before + 1U);
    roundie_elf_guard_status_t after;
    roundie_elf_guard_status(&after);
    assert(!after.recheck_pending);
    assert(after.checks == before.checks + 1U);
    if (recheck_fails) {
        assert(load_count == loads);
        assert(after.state == ROUNDIE_ELF_GUARD_FAILED && after.failures == before.failures + 1U);
        assert(after.lost == 0x01U);
        uint8_t *again = heap_caps_malloc(fixture_size, 0);
        memcpy(again, fixture, fixture_size);
        assert(roundie_elf_start(again, fixture_size) == ESP_ERR_NOT_SUPPORTED ||
               roundie_elf_submit(again, fixture_size) == ESP_ERR_NOT_SUPPORTED);
        heap_caps_free(again);
    } else {
        assert(load_count == loads + 1U);
        assert(after.state == ROUNDIE_ELF_GUARD_ARMED && after.failures == before.failures);
    }
    assert(!roundie_elf_busy() && !roundie_elf_input_busy());
    assert(live_bytes == 0 && allocations_live == 0);
    atomic_store(&guard_state, GUARD_PENDING);
}

static void validation_tests(void)
{
    uint8_t copy[ROUNDIE_ELF_MAX_FILE];
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(fixture, fixture_size, &info, error));
    assert(info.imports == 1 && info.relocations > 0);
    for (size_t size = 0; size < fixture_size; size++) {
        assert(!roundie_elf_validate(fixture, size, &info, error));
    }
    const struct {unsigned offset; unsigned bytes; uint32_t value;} mutations[] = {
        {0, 1, 0}, {4, 1, 2}, {5, 1, 2}, {18, 2, EM_ARM},
        {16, 2, ET_EXEC}, {24, 4, 0}, {32, 4, 0xfffffffc},
        {28, 4, 0xfffffffc}, {48, 2, 129}, {50, 2, 0xffff},
    };
    for (unsigned i = 0; i < sizeof(mutations) / sizeof(mutations[0]); i++) {
        memcpy(copy, fixture, fixture_size);
        memcpy(copy + mutations[i].offset, &mutations[i].value, mutations[i].bytes);
        assert(!roundie_elf_validate(copy, fixture_size, &info, error));
    }
    Elf32_Ehdr header;
    memcpy(&header, fixture, sizeof(header));
    for (unsigned i = 1; i < header.e_shnum; i++) {
        Elf32_Shdr sh;
        unsigned offset = header.e_shoff + i * sizeof(sh);
        memcpy(&sh, fixture + offset, sizeof(sh));
        if (sh.sh_type == SHT_PROGBITS && sh.sh_flags == SHF_ALLOC && sh.sh_size > 12) {
            /* A physically observed loader limitation: rounded text must not
             * absorb the beginning of adjacent readonly application data. */
            roundie_elf_info_t valid;
            assert(roundie_elf_validate(fixture, fixture_size, &valid, error));
            memcpy(copy, fixture, fixture_size);
            ((Elf32_Shdr *)(copy + offset))->sh_addr =
                valid.sections[0].address + valid.code_bytes - 1;
            assert(!roundie_elf_validate(copy, fixture_size, &info, error));
            assert(strcmp(error, "rounded-text-overlap") == 0);
        }
        memcpy(copy, fixture, fixture_size);
        ((Elf32_Shdr *)(copy + offset))->sh_offset = 0xfffffffc;
        if (sh.sh_type != SHT_NOBITS) {
            assert(!roundie_elf_validate(copy, fixture_size, &info, error));
        }
        if (sh.sh_type == SHT_RELA && sh.sh_size != 0) {
            memcpy(copy, fixture, fixture_size);
            ((Elf32_Rela *)(copy + sh.sh_offset))->r_info = 1; /* R_XTENSA_32 unsupported */
            assert(!roundie_elf_validate(copy, fixture_size, &info, error));
            memcpy(copy, fixture, fixture_size);
            ((Elf32_Rela *)(copy + sh.sh_offset))->r_offset = 0xfffffffc;
            assert(!roundie_elf_validate(copy, fixture_size, &info, error));
            memcpy(copy, fixture, fixture_size);
            ((Elf32_Rela *)(copy + sh.sh_offset))->r_info = 0xffffff05;
            assert(!roundie_elf_validate(copy, fixture_size, &info, error));
        }
    }
    /* Legacy constructor sections: rename one unloaded section of the fixture. */
    Elf32_Shdr names;
    memcpy(&names, fixture + header.e_shoff + header.e_shstrndx * sizeof(names), sizeof(names));
    const char *renamed[] = {".init", ".fini", ".ctors", ".dtors", ".ctors.1"};
    unsigned refused = 0;
    for (unsigned i = 1; i < header.e_shnum; i++) {
        Elf32_Shdr sh;
        memcpy(&sh, fixture + header.e_shoff + i * sizeof(sh), sizeof(sh));
        unsigned offset = names.sh_offset + sh.sh_name;
        if (strcmp((const char *)fixture + offset, ".rela.dyn") != 0 || sh.sh_size == 0) {
            continue;
        }
        for (unsigned j = 0; j < sizeof(renamed) / sizeof(renamed[0]); j++) {
            memcpy(copy, fixture, fixture_size);
            memcpy(copy + offset, renamed[j], strlen(renamed[j]) + 1);
            assert(!roundie_elf_validate(copy, fixture_size, &info, error));
            assert(strcmp(error, "unsupported-initializer-section") == 0);
            refused++;
        }
    }
    assert(refused == 5);
    /* Same rename for .got.loc, which elf_loader would put in executable memory. */
    for (unsigned i = 1; i < header.e_shnum; i++) {
        Elf32_Shdr sh;
        memcpy(&sh, fixture + header.e_shoff + i * sizeof(sh), sizeof(sh));
        unsigned offset = names.sh_offset + sh.sh_name;
        if (strcmp((const char *)fixture + offset, ".rela.dyn") == 0 && sh.sh_size != 0) {
            memcpy(copy, fixture, fixture_size);
            memcpy(copy + offset, ".got.loc", sizeof(".got.loc"));
            assert(!roundie_elf_validate(copy, fixture_size, &info, error));
            assert(strcmp(error, "unsupported-got-loc-section") == 0);
            refused++;
        }
    }
    assert(refused == 6);
    assert(roundie_elf_import_allowed("rep_abi_v2"));
    assert(roundie_elf_import_allowed("rep_abi_v3"));
    assert(roundie_elf_import_allowed("rep_storage_v1"));
    assert(roundie_elf_import_allowed("rep_audio_v1"));
    const char *forbidden[] = {"malloc", "esp_restart", "xTaskCreate", "rep_abi_v4", "rep_abi_v1_suffix", "rep_storage_v2",
                               "rep_audio_v2", "roundie_audio_stream_open", "", NULL};
    for (unsigned i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++) {
        assert(!roundie_elf_import_allowed(forbidden[i]));
    }
    /* Deterministic bounded mutation corpus under ASan/UBSan. */
    uint32_t random = 12345;
    for (unsigned i = 0; i < 4000; i++) {
        memcpy(copy, fixture, fixture_size);
        random = random * 1664525U + 1013904223U;
        size_t offset = random % fixture_size;
        copy[offset] ^= (uint8_t)(random >> 24);
        roundie_elf_validate(copy, fixture_size, &info, error);
    }
}

/* .data.rel.ro is loaded data the application may read, never write. */
static void relro_region_tests(void)
{
    static uint8_t constants[16];
    esp_elf_t saved = image;
    memset(&image, 0, sizeof(image));
    image.sec[ELF_SEC_DRLRO] = (esp_elf_sec_t){.addr = (uintptr_t)constants, .size = sizeof(constants)};
    assert(roundie_elf_loader_contains(constants, sizeof(constants), ROUNDIE_ELF_REGION_DATA));
    assert(!roundie_elf_loader_contains(constants, 1, ROUNDIE_ELF_REGION_WRITABLE));
    image = saved;
}

static void control_step(roundie_elf_control_t operation)
{
    assert(roundie_elf_control(status.instance, operation) == ESP_OK);
    assert(roundie_elf_control(status.instance, operation) == ESP_ERR_INVALID_STATE);
    roundie_elf_step(esp_timer_get_time());
    roundie_elf_status_t result;
    roundie_elf_status(&result);
    assert(result.control_submitted == result.control_completed);
}

static bool clock_now(roundie_elf_clock_t *out)
{
    *out = (roundie_elf_clock_t){esp_timer_get_time(), 20000, 0, 1};
    return true;
}

/* As after an ABI 3 clock application (the watch home): its clock
 * subscription must not carry over to a following ABI 2 application.
 * Firmware 0.3.53 delivered a clock event to the event example on the 1.85B
 * after a time sync (M8), and the example returned -4. */
static void clock_leak_tests(void)
{
    runtime_mode = 0;
    memset(runtime_callbacks, 0, sizeof(runtime_callbacks));
    clock_app = true;
    clock_sent = false;
    clock_check_us = 0;
    roundie_elf_set_clock_source(clock_now);
    roundie_elf_set_allowed(true);
    assert(roundie_elf_prepare());
    assert(roundie_elf_execute(fixture, fixture_size));
    assert(status.state == ROUNDIE_ELF_RUNNING);
    for (unsigned i = 0; i < 4; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    assert(status.state == ROUNDIE_ELF_RUNNING && mailbox.count == 0);
    roundie_elf_set_clock_source(NULL);
    control_step(ROUNDIE_ELF_STOP);
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(status.state == ROUNDIE_ELF_UNLOADED && live_bytes == 0 && allocations_live == 0);
}

/* E5b: after a step, the executor's wait hint is the instance's next real
 * deadline, short while events are left, and none (wait for a wake) when
 * nothing is due: suspended, unloaded. A UI error wakes the executor. */
static void wait_hint_tests(void)
{
    runtime_mode = 0;
    memset(runtime_callbacks, 0, sizeof(runtime_callbacks));
    int64_t saved_step = mock_step;
    mock_step = 0;
    roundie_elf_set_allowed(true);
    assert(roundie_elf_prepare());
    assert(roundie_elf_execute(fixture, fixture_size));
    assert(status.state == ROUNDIE_ELF_RUNNING && status.timer_handle != 0);
    int64_t now = esp_timer_get_time();
    uint32_t hint = roundie_elf_step(now);
    assert(timer_due_us > now && hint == (uint32_t)(timer_due_us - now) && hint <= 250000U);
    /* Two posts, one delivery per step: the second must not wait for the
     * timer, whose deadline is later. */
    assert(roundie_elf_post(status.instance, 1) == ESP_OK);
    assert(roundie_elf_post(status.instance, 2) == ESP_OK);
    assert(roundie_elf_step(now) == ROUNDIE_ELF_WAIT_SHORT_US);
    assert(roundie_elf_step(now) == hint && mailbox.count == 0);
    /* Due: delivered at once, then the next period is the hint. */
    mock_clock = timer_due_us;
    assert(roundie_elf_step(mock_clock) == 250000U);
    /* The clock check of a clock application is a deadline too. */
    clock_app = true;
    clock_check_us = mock_clock + 1000;
    roundie_elf_set_clock_source(clock_now);
    assert(roundie_elf_step(mock_clock) == 1000U); /* earlier than the timer */
    clock_app = false;
    roundie_elf_set_clock_source(NULL);
#ifndef ROUNDIE_UI_INTEGRATION
    assert(ui_error_wake == roundie_elf_wake);
    unsigned gives = wake_gives;
    ui_error_wake();
    assert(wake_gives == gives + 1U);
#endif
    control_step(ROUNDIE_ELF_SUSPEND);
    assert(status.state == ROUNDIE_ELF_SUSPENDED && roundie_elf_step(mock_clock) == ROUNDIE_ELF_WAIT_NONE);
    control_step(ROUNDIE_ELF_STOP);
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(status.state == ROUNDIE_ELF_UNLOADED && roundie_elf_step(mock_clock) == ROUNDIE_ELF_WAIT_NONE);
    assert(live_bytes == 0 && allocations_live == 0);
    mock_step = saved_step;
}

static roundie_elf_budget_t budget_now(void)
{
    roundie_elf_budget_t counters;
    roundie_elf_budget(&counters, NULL);
    return counters;
}

/* Posts one USER event costing cost_us and steps until it is dispatched; a
 * TIMER event queued ahead of it is dispatched first at no cost. */
static void budget_dispatch(uint32_t generation, uint32_t value, uint32_t cost_us)
{
    unsigned before = value_count;
    event_cost_us = cost_us;
    assert(roundie_elf_post(generation, value) == ESP_OK);
    for (unsigned i = 0; i < 4 && value_count == before; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    assert(value_count == before + 1 && values[before] == value);
    event_cost_us = 0;
}

/* Deterministic callback budget and mailbox cases (M9): mock time advances
 * only by the cost a callback declares, so each duration is exact. */
static void budget_tests(void)
{
    runtime_mode = 0;
    memset(runtime_callbacks, 0, sizeof(runtime_callbacks));
    value_count = 0;
    roundie_elf_budget_t boot_before;
    roundie_elf_budget(NULL, &boot_before);
    mock_step = 0;
    roundie_elf_set_allowed(true);
    assert(roundie_elf_prepare());
    uint32_t generation = status.instance;
    assert(roundie_elf_execute(fixture, fixture_size));
    assert(status.state == ROUNDIE_ELF_RUNNING);
    roundie_elf_budget_t counters = budget_now();
    assert(counters.instance == generation && counters.dropped == 0 && counters.discarded == 0);
    for (unsigned i = 1; i < ROUNDIE_ELF_BUDGET_BUCKETS; i++) {
        assert(counters.buckets[i] == 0);
    }

    /* 1-3: in budget, at the near threshold and at the limit, over by 1 us. */
    const uint32_t costs[] = {500, 5000, 79999, 80000, 100000, 100001};
    const unsigned expected[] = {0, 1, 2, 3, 3, 4};
    for (unsigned i = 0; i < sizeof(costs) / sizeof(costs[0]); i++) {
        roundie_elf_budget_t previous = budget_now();
        budget_dispatch(generation, i, costs[i]);
        counters = budget_now();
        assert(counters.buckets[expected[i]] == previous.buckets[expected[i]] + 1);
        for (unsigned bucket = 1; bucket < ROUNDIE_ELF_BUDGET_BUCKETS; bucket++) {
            if (bucket != expected[i]) {
                assert(counters.buckets[bucket] == previous.buckets[bucket]);
            }
        }
        assert(status.over_budget == (costs[i] > ROUNDIE_ELF_CALLBACK_BUDGET_US));
        assert(status.state == ROUNDIE_ELF_RUNNING);
    }
    assert(counters.callback_max_us == 100001 && status.callback_max_us == 100001);

    /* 4: a series of expensive callbacks is counted; the budget is soft and
     * the application keeps running (a native callback cannot be preempted). */
    for (uint32_t i = 0; i < 5; i++) {
        budget_dispatch(generation, 10 + i, 90000);
    }
    for (uint32_t i = 0; i < 3; i++) {
        budget_dispatch(generation, 20 + i, 150000);
    }
    counters = budget_now();
    assert(counters.buckets[3] == 2 + 5 && counters.buckets[4] == 1 + 3);
    assert(counters.callback_max_us == 150000 && status.state == ROUNDIE_ELF_RUNNING);
    assert(counters.callbacks == status.callbacks);

    /* Drain a due timer with time frozen, so nothing else enters the queue. */
    for (unsigned i = 0; i < 4; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    assert(mailbox.count == 0);

    /* 5: overflow refuses the newest event and keeps the queued ones. */
    value_count = 0;
    for (uint32_t i = 0; i < ROUNDIE_ELF_EVENT_CAPACITY; i++) {
        assert(roundie_elf_post(generation, 100 + i) == ESP_OK);
    }
    assert(roundie_elf_post(generation, 199) == ESP_ERR_NO_MEM);
    counters = budget_now();
    assert(counters.queue_peak == ROUNDIE_ELF_EVENT_CAPACITY && counters.dropped == 1);

    /* 6: backpressure clears after one dispatch; the queue keeps FIFO order. */
    roundie_elf_step(esp_timer_get_time());
    assert(value_count == 1 && values[0] == 100);
    assert(roundie_elf_post(generation, 108) == ESP_OK);
    assert(roundie_elf_post(generation, 199) == ESP_ERR_NO_MEM);
    for (unsigned i = 0; i < ROUNDIE_ELF_EVENT_CAPACITY && mailbox.count != 0; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    assert(mailbox.count == 0 && value_count == ROUNDIE_ELF_EVENT_CAPACITY + 1);
    for (unsigned i = 0; i < value_count; i++) {
        assert(values[i] == 100 + i);
    }
    counters = budget_now();
    assert(counters.dropped == 2 && counters.queue_peak == ROUNDIE_ELF_EVENT_CAPACITY);

    /* Latency: the third of three queued 30 ms events waits for two. */
    value_count = 0;
    event_cost_us = 30000;
    for (uint32_t i = 0; i < 3; i++) {
        assert(roundie_elf_post(generation, i) == ESP_OK);
    }
    for (unsigned i = 0; i < 3; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    event_cost_us = 0;
    assert(value_count == 3 && budget_now().latency_max_us >= 60000);

    /* 7: an event for a previous instance is rejected as stale. */
    uint32_t rejected = budget_now().rejected;
    assert(roundie_elf_post(generation - 1, 0) == ESP_ERR_INVALID_STATE);
    assert(budget_now().rejected == rejected + 1);

    /* 8: stop with pending events discards them without a callback. */
    uint32_t event_callbacks = runtime_callbacks[2];
    for (uint32_t i = 0; i < 3; i++) {
        assert(roundie_elf_post(generation, 200 + i) == ESP_OK);
    }
    control_step(ROUNDIE_ELF_STOP);
    assert(status.state == ROUNDIE_ELF_STOPPED && runtime_callbacks[2] == event_callbacks);
    counters = budget_now();
    assert(counters.discarded == 3);
    /* Refused: the post from runtime_stop and this one after stop. */
    assert(roundie_elf_post(generation, 1) == ESP_ERR_INVALID_STATE);
    assert(budget_now().rejected == rejected + 3);
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(status.state == ROUNDIE_ELF_UNLOADED && live_bytes == 0 && allocations_live == 0);
    assert(budget_now().discarded == 3);

    /* Boot totals accumulate across instances; the next instance resets. */
    roundie_elf_budget_t boot;
    roundie_elf_budget(&counters, &boot);
    assert(boot.callbacks >= boot_before.callbacks + counters.callbacks);
    assert(boot.dropped == boot_before.dropped + 2 && boot.discarded == boot_before.discarded + 3);
    assert(boot.callback_max_us >= 150000);
    mock_step = 1000;
    value_count = 0;
    puts("Executor budget/mailbox PASS: 8 deterministic cases with exact boundaries; soft budget");
}

/* M9.1 origin classification: overflow first, then PC in the loaded text,
 * then the executor stack and the phase. Attribution to the application
 * needs an image loaded and application code running (load or callback). */
static roundie_elf_crash_report_t classify_case(bool loaded, uint32_t phase, uint32_t trigger, uint32_t pc,
                                                uint32_t sp, uint32_t excvaddr)
{
    roundie_elf_crash_report_t report = {.loaded = loaded, .fault = true};
    report.context = (roundie_elf_crash_context_t){.text_exec = 0x42010000,
        .sections = {{0x0, 0x3c010000, 0x200}, {0x400, 0x3fc90000, 0x40}}};
    report.details.pc = pc;
    report.details.sp = sp;
    report.details.excvaddr = excvaddr;
    report.details.phase = phase;
    report.details.trigger = trigger;
    report.details.stack = (roundie_elf_crash_stack_t){
        .guard_low = 0x3c200000, .stack_low = 0x3c210000, .limit = 0x3c21a000, .stack_high = 0x3c220000, .armed = 1};
    return report;
}

static void crash_classify_tests(void)
{
    const uint32_t app_pc = 0x42010010;
    const uint32_t core_pc = 0x40380000;
    const uint32_t executor_sp = 0x3c21f000;
    const uint32_t red_zone_sp = 0x3c215000;
    const uint32_t guard_sp = 0x3c20fff0;
    const uint32_t other_sp = 0x3fcb0000;
    struct {
        bool loaded;
        uint32_t phase;
        uint32_t trigger;
        uint32_t pc;
        uint32_t sp;
        uint32_t excvaddr;
        roundie_elf_crash_origin_t origin;
    } cases[] = {
        /* 1: the monitor fired while an application callback ran */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_MONITOR, core_pc, other_sp, 0,
         ROUNDIE_ELF_ORIGIN_APP_STACK_OVERFLOW},
        /* 2: SP in the red zone or the guard page without the monitor (masked) */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, app_pc, red_zone_sp, 0,
         ROUNDIE_ELF_ORIGIN_APP_STACK_OVERFLOW},
        {true, ROUNDIE_ELF_PHASE_LOAD, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, guard_sp, 0,
         ROUNDIE_ELF_ORIGIN_APP_STACK_OVERFLOW},
        /* 3: a load or store into the guard page */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, app_pc, executor_sp, 0x3c208000,
         ROUNDIE_ELF_ORIGIN_APP_STACK_OVERFLOW},
        /* 4: executor overflow with no application code running is the core's */
        {true, ROUNDIE_ELF_PHASE_IDLE, ROUNDIE_ELF_TRIGGER_MONITOR, core_pc, other_sp, 0,
         ROUNDIE_ELF_ORIGIN_EXECUTOR_STACK_OVERFLOW},
        {false, ROUNDIE_ELF_PHASE_LOAD, ROUNDIE_ELF_TRIGGER_MONITOR, core_pc, other_sp, 0,
         ROUNDIE_ELF_ORIGIN_EXECUTOR_STACK_OVERFLOW},
        /* 5: PC in the loaded text, either bus */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, app_pc, executor_sp, 0,
         ROUNDIE_ELF_ORIGIN_APP_CODE},
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, 0x3c010010, executor_sp, 0,
         ROUNDIE_ELF_ORIGIN_APP_CODE},
        /* 6: firmware code on the executor during a callback (an API call) */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, executor_sp, 0,
         ROUNDIE_ELF_ORIGIN_APP_CALLBACK},
        /* 7: another task or an interrupt while a callback ran: not attributed */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, other_sp, 0,
         ROUNDIE_ELF_ORIGIN_CORE_WHILE_APP_ACTIVE},
        /* 8: the monitor fired under another task */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_FOREIGN, core_pc, other_sp, 0,
         ROUNDIE_ELF_ORIGIN_CORE_WHILE_APP_ACTIVE},
        /* 9: executor between callbacks or unloading */
        {true, ROUNDIE_ELF_PHASE_IDLE, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, executor_sp, 0,
         ROUNDIE_ELF_ORIGIN_EXECUTOR_CORE},
        {true, ROUNDIE_ELF_PHASE_UNLOAD, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, executor_sp, 0,
         ROUNDIE_ELF_ORIGIN_EXECUTOR_CORE},
        /* 10: no image: an application PC is just an address */
        {false, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, app_pc, executor_sp, 0,
         ROUNDIE_ELF_ORIGIN_EXECUTOR_CORE},
        {false, ROUNDIE_ELF_PHASE_IDLE, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, other_sp, 0,
         ROUNDIE_ELF_ORIGIN_CORE},
        /* 11: stack top is exclusive, the limit is inclusive of usable stack */
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, 0x3c220000, 0,
         ROUNDIE_ELF_ORIGIN_CORE_WHILE_APP_ACTIVE},
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, 0x3c21a000, 0,
         ROUNDIE_ELF_ORIGIN_APP_CALLBACK},
        {true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION, core_pc, 0x3c219ff0, 0,
         ROUNDIE_ELF_ORIGIN_APP_STACK_OVERFLOW},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        roundie_elf_crash_report_t report = classify_case(cases[i].loaded, cases[i].phase, cases[i].trigger,
                                                          cases[i].pc, cases[i].sp, cases[i].excvaddr);
        roundie_elf_crash_origin_t origin = roundie_elf_crash_classify(&report);
        if (origin != cases[i].origin) {
            fprintf(stderr, "classify case %u: %s, expected %s\n", i, roundie_elf_crash_origin_name(origin),
                    roundie_elf_crash_origin_name(cases[i].origin));
        }
        assert(origin == cases[i].origin);
    }
    /* Without a guarded stack (zero layout) nothing is an overflow. */
    roundie_elf_crash_report_t plain = classify_case(true, ROUNDIE_ELF_PHASE_CALLBACK, ROUNDIE_ELF_TRIGGER_EXCEPTION,
                                                     core_pc, 0x3c215000, 0x3c208000);
    plain.details.stack = (roundie_elf_crash_stack_t){0};
    assert(roundie_elf_crash_classify(&plain) == ROUNDIE_ELF_ORIGIN_CORE_WHILE_APP_ACTIVE);
    plain.fault = false;
    assert(roundie_elf_crash_classify(&plain) == ROUNDIE_ELF_ORIGIN_NONE);
    assert(strcmp(roundie_elf_crash_origin_name(ROUNDIE_ELF_ORIGIN_APP_STACK_OVERFLOW), "app_stack_overflow") == 0);
    assert(strcmp(roundie_elf_crash_phase_name(ROUNDIE_ELF_PHASE_UNLOAD), "unload") == 0);
    assert(strcmp(roundie_elf_crash_phase_name(9), "unknown") == 0);

    /* The panic hook path stores the live phase, monitor and layout; a v1
     * record (M9 firmware) reads as absent after the update. */
    roundie_elf_crash_stack_t layout = {0x3c200000, 0x3c210000, 0x3c21a000, 0x3c220000, 1};
    roundie_elf_crash_executor(&layout);
    roundie_elf_crash_phase(ROUNDIE_ELF_PHASE_CALLBACK);
    /* An ignored monitor hit is only counted: it marks no fault. */
    uint32_t spurious = roundie_elf_crash_monitor_spurious_count();
    roundie_elf_crash_monitor_spurious();
    assert(roundie_elf_crash_monitor_spurious_count() == spurious + 1U);
    uint32_t deferred = roundie_elf_crash_monitor_deferred_count();
    roundie_elf_crash_monitor_deferred();
    assert(roundie_elf_crash_monitor_deferred_count() == deferred + 1U);
    uint32_t off_ms = roundie_elf_crash_monitor_off_total_ms();
    roundie_elf_crash_monitor_rearmed(1500U);
    roundie_elf_crash_monitor_rearmed(700U);
    /* The total keeps sub-millisecond remainders: 1500 + 700 + 800 us = 3 ms. */
    roundie_elf_crash_monitor_rearmed(800U);
    assert(roundie_elf_crash_monitor_off_total_ms() == off_ms + 3U);
    assert(roundie_elf_crash_monitor_off_max_us() >= 1500U);
    uint32_t longest = roundie_elf_crash_monitor_off_max_us();
    roundie_elf_crash_monitor_rearmed(longest + 1U);
    assert(roundie_elf_crash_monitor_off_max_us() == longest + 1U);
    /* A cache MMU fault counts as an overflow only with the executor running
     * on its core, the address in the top 32 KiB of the guard, and the red
     * zone used (layout: guard 3c200000, red zone 3c210000, limit 3c21a000). */
    const uint32_t used = 0x3c2100c0;
    assert(roundie_elf_crash_guard_overflow(&layout, 0x3c20fdf0, true, used));
    assert(roundie_elf_crash_guard_overflow(&layout, 0x3c20fffc, true, used));
    assert(roundie_elf_crash_guard_overflow(&layout, 0x3c208000, true, 0x3c219ffc));
    assert(!roundie_elf_crash_guard_overflow(&layout, 0x3c207ffc, true, used)); /* deeper: ambiguous */
    assert(!roundie_elf_crash_guard_overflow(&layout, 0x3c210000, true, used)); /* red zone, mapped */
    assert(!roundie_elf_crash_guard_overflow(&layout, 0x3c1ffffc, true, used)); /* below the guard */
    assert(!roundie_elf_crash_guard_overflow(&layout, 0x3c20fdf0, false, used)); /* executor not running */
    assert(!roundie_elf_crash_guard_overflow(&layout, 0x3c20fdf0, true, 0x3c21a000)); /* red zone untouched */
    assert(!roundie_elf_crash_guard_overflow(&layout, 0x3c20fdf0, true, 0x3c21c000)); /* used only above */
    roundie_elf_crash_stack_t no_stack = {0};
    assert(!roundie_elf_crash_guard_overflow(&no_stack, 0x3c20fdf0, true, used));
    assert(crash_trigger_now == ROUNDIE_ELF_TRIGGER_EXCEPTION && crash_monitor_pc == 0);
    roundie_elf_crash_monitor(0x42010020, true);
    /* The panicking image's identity is stamped by the fault itself, not
     * taken from the hook's argument or the next boot's image. */
    uint8_t firmware_sha[32];
    for (unsigned i = 0; i < sizeof(firmware_sha); i++) {
        firmware_sha[i] = (uint8_t)(0xa0U + i);
    }
    roundie_elf_crash_firmware(firmware_sha);
    roundie_elf_crash_fault_t fault = {.pc = 0x40380000, .sp = 0x3fcb0000, .phase = 3, .trigger = 0};
    roundie_elf_crash_fault(&fault);
    assert(memcmp(crash_retained.details.firmware, firmware_sha, ROUNDIE_ELF_CRASH_FIRMWARE) == 0);
    assert(crash_valid() && crash_retained.details.phase == ROUNDIE_ELF_PHASE_CALLBACK &&
           crash_retained.details.trigger == ROUNDIE_ELF_TRIGGER_MONITOR &&
           crash_retained.details.monitor_pc == 0x42010020 && crash_retained.details.stack.limit == 0x3c21a000);
    roundie_elf_crash_phase(ROUNDIE_ELF_PHASE_IDLE);
    crash_monitor_pc = 0;
    crash_trigger_now = ROUNDIE_ELF_TRIGGER_EXCEPTION;
    /* Out-of-range enums with a matching checksum are not a record either. */
    crash_record_t saved = crash_retained;
    crash_retained.details.trigger = ROUNDIE_ELF_TRIGGER_FOREIGN + 1U;
    crash_retained.crc = crash_checksum(&crash_retained);
    assert(!crash_valid());
    crash_retained = saved;
    crash_retained.details.phase = ROUNDIE_ELF_PHASE_UNLOAD + 1U;
    crash_retained.crc = crash_checksum(&crash_retained);
    assert(!crash_valid());
    crash_retained = saved;
    crash_retained.version = 1U;
    crash_retained.crc = crash_checksum(&crash_retained);
    roundie_elf_crash_boot();
    roundie_elf_crash_report_t report;
    assert(!roundie_elf_crash_last(&report) && crash_valid() && crash_retained.version == CRASH_VERSION);
    crash_stack_now = (roundie_elf_crash_stack_t){0};
}

/* Retained crash record (M9): load context, panic details, persistence across
 * simulated restarts until the next load, torn records, address mapping. */
static void crash_tests(void)
{
    memset(&crash_retained, 0xa5, sizeof(crash_retained)); /* power-on garbage */
    roundie_elf_crash_boot();
    roundie_elf_crash_report_t report;
    assert(!roundie_elf_crash_last(&report) && crash_valid() && crash_retained.loaded == 0);

    runtime_mode = 0;
    memset(runtime_callbacks, 0, sizeof(runtime_callbacks));
    value_count = 0;
    roundie_elf_set_allowed(true);
    assert(roundie_elf_prepare());
    uint32_t generation = status.instance;
    unsigned digests_before = digests;
    assert(roundie_elf_execute(fixture, fixture_size));
    assert(status.state == ROUNDIE_ELF_RUNNING && digests == digests_before + 1);
    assert(crash_valid() && crash_retained.loaded == 1 && crash_retained.fault == 0);
    const roundie_elf_crash_context_t *context = &crash_retained.context;
    assert(context->instance == generation && context->digest[1] == (uint8_t)(fixture[1] + 1));
    assert(context->sections[0].addr == (uint32_t)image.sec[ELF_SEC_TEXT].addr);
    assert(context->sections[0].size == image.sec[ELF_SEC_TEXT].size && context->text_exec == context->sections[0].addr);

    /* A panic inside application text, then a restart. */
    roundie_elf_crash_fault_t fault = {.pc = context->sections[0].addr + 4, .exccause = 29, .excvaddr = 0x10,
        .sp = 0x3fc90000, .exception = 4, .core = 1, .depth = 99,
        .frames = {context->sections[0].addr + 4, 0x40380000}};
    assert(!roundie_elf_crash_fresh());
    roundie_elf_crash_fault(&fault);
    roundie_elf_crash_boot();
    assert(roundie_elf_crash_last(&report) && report.loaded && report.fault && roundie_elf_crash_fresh());
    /* Attribution (app_main -> roundie_boot_begin): this reset's own record,
     * a fault reset, an application origin. */
    const uint8_t *attributed = roundie_elf_crash_attributed_digest(true);
    assert(attributed != NULL && memcmp(attributed, report.context.digest, 32) == 0);
    assert(roundie_elf_crash_attributed_digest(false) == NULL); /* not a panic or watchdog reset */
    assert(report.details.pc == fault.pc && report.details.exccause == 29 && report.details.excvaddr == 0x10);
    assert(report.details.depth == ROUNDIE_ELF_CRASH_FRAMES && report.context.instance == generation);
    uint32_t vaddr = 0;
    assert(roundie_elf_crash_locate(&report.context, report.details.pc, &vaddr) == 0 && vaddr == 4);
    assert(roundie_elf_crash_locate(&report.context, report.details.frames[1], &vaddr) == -1);
    roundie_elf_crash_boot(); /* Safe Mode, then RS1 REBOOT: still reported. */
    assert(roundie_elf_crash_last(&report) && report.fault && report.context.instance == generation);
    /* ...but no longer as this reset's fault: a later reset without a panic
     * record (power glitch, RTC watchdog) cannot be blamed on it. */
    assert(!roundie_elf_crash_fresh());
    assert(roundie_elf_crash_attributed_digest(true) == NULL); /* a record read before */
    roundie_elf_crash_fault(&fault);
    roundie_elf_crash_boot();
    assert(roundie_elf_crash_fresh());
    roundie_elf_crash_boot();
    assert(!roundie_elf_crash_fresh());
    /* A fresh panic outside the application (firmware PC, idle executor)
     * is not attributed although an application is loaded. */
    roundie_elf_crash_phase(ROUNDIE_ELF_PHASE_IDLE);
    roundie_elf_crash_fault(&(roundie_elf_crash_fault_t){.pc = 0x40380000, .sp = 0x3fc90000});
    roundie_elf_crash_boot();
    assert(roundie_elf_crash_fresh() && roundie_elf_crash_last(&report) && report.loaded);
    assert(roundie_elf_crash_attributed_digest(true) == NULL);

    /* Unload keeps the fault; the next load clears it. */
    control_step(ROUNDIE_ELF_STOP);
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(status.state == ROUNDIE_ELF_UNLOADED && crash_valid() && crash_retained.loaded == 0 &&
           crash_retained.fault == 1);
    /* A fresh application-text panic with no application loaded any more. */
    roundie_elf_crash_fault(&fault);
    roundie_elf_crash_boot();
    assert(roundie_elf_crash_fresh() && roundie_elf_crash_attributed_digest(true) == NULL);
    assert(roundie_elf_prepare());
    assert(roundie_elf_execute(fixture, fixture_size));
    assert(crash_retained.loaded == 1 && crash_retained.fault == 0 &&
           crash_retained.context.instance == status.instance);
    control_step(ROUNDIE_ELF_STOP);
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(status.state == ROUNDIE_ELF_UNLOADED && live_bytes == 0 && allocations_live == 0);

    /* A torn record is absent; a panic on a torn record keeps only the details. */
    crash_retained.context.text_exec ^= 1U;
    roundie_elf_crash_boot();
    assert(!roundie_elf_crash_last(&report) && crash_valid() && crash_retained.fault == 0);
    crash_retained.context.instance = 77; /* torn, not resealed */
    roundie_elf_crash_fault(&fault);
    roundie_elf_crash_boot();
    assert(roundie_elf_crash_last(&report) && report.fault && !report.loaded && report.context.instance == 0);

    /* Text matches its data-bus and instruction-bus addresses; ends are exclusive. */
    roundie_elf_crash_context_t map = {.text_exec = 0x42000000,
        .sections = {{0x0, 0x3c000000, 0x100}, {0x300, 0x3fc80000, 0}, {0x280, 0x3fc80100, 0x40},
                     {0x200, 0x3c100000, 0x20}}};
    assert(roundie_elf_crash_locate(&map, 0x42000010, &vaddr) == 0 && vaddr == 0x10);
    assert(roundie_elf_crash_locate(&map, 0x3c000010, &vaddr) == 0 && vaddr == 0x10);
    assert(roundie_elf_crash_locate(&map, 0x3c100004, &vaddr) == 3 && vaddr == 0x204);
    assert(roundie_elf_crash_locate(&map, 0x3fc8013f, &vaddr) == 2 && vaddr == 0x2bf);
    assert(roundie_elf_crash_locate(&map, 0x42000100, &vaddr) == -1);
    assert(roundie_elf_crash_locate(&map, 0x3fc80000, &vaddr) == -1); /* empty bss */
    assert(roundie_elf_crash_locate(&map, 0, &vaddr) == -1);
    crash_classify_tests();
    puts("ELF crash record PASS: context, panic details, restart persistence, torn record, address map, "
         "phase, origin classification");
}

static void runtime_tests(const char *path)
{
    FILE *source = fopen(path, "rb");
    assert(source != NULL);
    fixture_size = fread(fixture, 1, sizeof(fixture), source);
    assert(fclose(source) == 0);
    assert(roundie_elf_submit(fixture, fixture_size) == ESP_ERR_INVALID_ARG);
    clock_leak_tests();
    wait_hint_tests();
    budget_tests();
    crash_tests();
    for (runtime_mode = 0; runtime_mode <= 11; runtime_mode++) {
        memset(runtime_callbacks, 0, sizeof(runtime_callbacks));
        value_count = 0;
        roundie_elf_set_allowed(true);
        assert(roundie_elf_prepare());
        uint32_t generation = status.instance;
        assert(roundie_elf_execute(fixture, fixture_size));
        if (runtime_mode >= 1 && runtime_mode <= 4) {
            assert(status.state == ROUNDIE_ELF_UNLOADED && status.error[0] != '\0');
            assert(runtime_callbacks[6] == (runtime_mode <= 2 ? 1U : 0U));
            assert(runtime_callbacks[5] == (runtime_mode == 2 ? 1U : 0U));
        } else {
            assert(status.state == ROUNDIE_ELF_RUNNING && live_bytes != 0);
            assert(runtime_callbacks[0] == 1 && runtime_callbacks[1] == 1);
            assert(roundie_elf_control(generation, ROUNDIE_ELF_RESUME) == ESP_ERR_INVALID_STATE);
            assert(roundie_elf_post(generation - 1, 0) == ESP_ERR_INVALID_STATE);
            for (uint32_t i = 0; i < ROUNDIE_ELF_EVENT_CAPACITY; i++) {
                assert(roundie_elf_post(generation, i) == ESP_OK);
            }
            assert(roundie_elf_post(generation, 9) == ESP_ERR_NO_MEM);
            current_task = (void *)2;
            roundie_elf_step(esp_timer_get_time());
            assert(runtime_callbacks[2] == 0);
            current_task = (void *)1;
            for (uint32_t i = 0; i < ROUNDIE_ELF_EVENT_CAPACITY; i++) {
                roundie_elf_step(esp_timer_get_time());
            }
            if (runtime_mode == 5 || runtime_mode == 10) {
                assert(status.state == ROUNDIE_ELF_UNLOADED);
                assert(value_count == 1);
            } else {
                assert(value_count == ROUNDIE_ELF_EVENT_CAPACITY);
                for (unsigned i = 0; i < value_count; i++) {
                    assert(values[i] == i);
                }
                assert(post_event(generation, REP2_EVENT_TIMER, status.timer_handle, mock_clock) == ESP_OK);
                assert(post_event(generation, REP2_EVENT_TIMER, status.timer_handle, mock_clock) == ESP_OK);
                assert(mailbox.count == 1 && mailbox.coalesced == 1);
                assert(roundie_elf_post(generation, 42) == ESP_OK);
                control_step(ROUNDIE_ELF_SUSPEND); /* Serviceable with queued events. */
                if (runtime_mode == 6) {
                    assert(status.state == ROUNDIE_ELF_UNLOADED);
                } else {
                    assert(status.state == ROUNDIE_ELF_SUSPENDED && mailbox.count == 0);
                    assert(roundie_elf_control(generation, ROUNDIE_ELF_SUSPEND) == ESP_ERR_INVALID_STATE);
                    assert(roundie_elf_post(generation, 8) == ESP_ERR_INVALID_STATE);
                    unsigned callbacks_before = status.callbacks;
                    mock_clock += 1000000;
                    roundie_elf_step(esp_timer_get_time());
                    assert(status.callbacks == callbacks_before);
                    if (runtime_mode != 11) {
                        control_step(ROUNDIE_ELF_RESUME);
                    }
                    if (runtime_mode == 7) {
                        assert(status.state == ROUNDIE_ELF_UNLOADED);
                    } else {
                        if (runtime_mode != 11) {
                            mock_clock += 300000;
                            roundie_elf_step(esp_timer_get_time());
                            assert(status.timers_delivered == 1);
                        }
                        control_step(ROUNDIE_ELF_STOP); /* Both running and suspended. */
                        assert(status.state == (runtime_mode == 8 ? ROUNDIE_ELF_UNLOADED : ROUNDIE_ELF_STOPPED));
                        assert(roundie_elf_post(generation, 1) == ESP_ERR_INVALID_STATE);
                        if (status.state != ROUNDIE_ELF_UNLOADED) {
                            control_step(ROUNDIE_ELF_STOP); /* Idempotent, no callback duplication. */
                            assert(runtime_callbacks[5] == 1);
                            control_step(ROUNDIE_ELF_UNLOAD);
                        }
                    }
                }
            }
        }
        assert(status.state == ROUNDIE_ELF_UNLOADED && live_bytes == 0 && allocations_live == 0);
        assert(rep_abi_v2(2) == NULL && runtime_api->timer_cancel(generation, old_timer) == -1);
        unsigned callbacks_before = status.callbacks;
        control_step(ROUNDIE_ELF_UNLOAD);
        assert(status.callbacks == callbacks_before);
        roundie_elf_status_t result;
        roundie_elf_status(&result);
        assert(result.resources_outstanding == 0 && result.queue_depth == 0);
        assert(result.timer_handle == 0 && result.subscriptions == 0);
        assert(result.before.internal_free == result.after.internal_free);
        assert(roundie_elf_post(generation, 42) == ESP_ERR_INVALID_STATE);
        roundie_elf_step(esp_timer_get_time());
        assert(status.callbacks == callbacks_before);
    }
    puts("ABI2 production lifecycle/events/resources PASS: 12 bounded modes; no Xtensa execution on host");
}

static void abi4_load(unsigned app_mode, const unsigned char *bytes, size_t size)
{
    abi4_mode = app_mode;
    memset(abi4_calls, 0, sizeof(abi4_calls));
    memset(&abi4_data, 0, sizeof(abi4_data));
    roundie_elf_set_allowed(true);
    assert(roundie_elf_prepare());
    assert(roundie_elf_execute(bytes, size));
}

/* Unloaded with nothing left: memory, handles, events, ELF image. */
static void abi4_unloaded(uint32_t generation)
{
    assert(status.state == ROUNDIE_ELF_UNLOADED && live_bytes == 0 && allocations_live == 0);
    roundie_elf_status_t result;
    roundie_elf_status(&result);
    assert(result.resources_outstanding == 0 && result.queue_depth == 0 && result.alloc_bytes == 0);
    assert(core4.phase == REP4_PHASE_IDLE && rep4_handles_count(&core4.handles, generation) == 0);
    assert(!rep4_core_next(&core4, &abi4_data.events[0]));
    /* No call path into the unloaded instance: the table refuses its id. */
    abi4_data.limits.struct_size = sizeof(abi4_data.limits);
    assert(abi4_core->limits(generation, &abi4_data.limits) == REP_ERR_INVALID);
    unsigned callbacks = status.callbacks;
    roundie_elf_step(esp_timer_get_time());
    assert(status.callbacks == callbacks);
}

static const rep_event_v4_t *abi4_find(rep_handle_t handle)
{
    for (uint32_t i = 0; i < abi4_data.event_count; i++) {
        if (abi4_data.events[i].handle == handle) {
            return &abi4_data.events[i];
        }
    }
    assert(false);
    return NULL;
}

static uint32_t abi4_expirations(const rep_event_v4_t *event)
{
    rep_core_timer_event_t tick;
    assert(event->service == REP_SVC_CORE && event->kind == REP_CORE_EVENT_TIMER);
    assert(event->payload_length == sizeof(tick));
    memcpy(&tick, event->data, sizeof(tick));
    return tick.expirations;
}


/* A worker finishing an operation (section 8.2): results freed exactly once,
 * by the worker when nobody will read them, else by the release hook. */
static void abi4_finish(uint32_t token, int32_t result)
{
    if (roundie_elf_op_finish(token, result, 7, &token, sizeof(token)) != REP_OK) {
        abi4_worker_freed[token]++;
    }
}

static void abi4_work(uint32_t token, unsigned spins)
{
    bool detached = false;
    int32_t begun = roundie_elf_op_begin(token, &detached);
    if (begun != REP_OK) {
        abi4_finish(token, begun == REP_ERR_STOPPING ? REP_ERR_STOPPING : REP_ERR_CANCELLED);
        return;
    }
    for (unsigned i = 0; i < spins; i++) {
        if (roundie_elf_op_should_stop(token)) {
            abi4_finish(token, REP_ERR_CANCELLED);
            return;
        }
    }
    abi4_finish(token, REP_OK);
}

static void abi4_freed_once(void)
{
    for (uint32_t i = 0; i < ABI4_OPS; i++) {
        uint32_t token = abi4_data.tokens[i];
        assert(abi4_released[token] + abi4_worker_freed[token] == 1);
    }
    assert(rep4_core_op_count(&core4) == 0);
}

typedef struct {
    uint32_t tokens[ABI4_OPS];
    unsigned seed;
} abi4_race_t;

static void *abi4_race_worker(void *argument)
{
    abi4_race_t *race = argument;
    for (uint32_t i = 0; i < ABI4_OPS; i++) {
        race->seed = race->seed * 1103515245U + 12345U;
        abi4_work(race->tokens[i], (race->seed >> 16) % 400U);
    }
    return NULL;
}

static void abi4_operation_tests(void)
{
    /* ABI4_TEST_SERVICE's released hook came with roundie_elf_service_add
     * (main); a second add of the service is refused. */
    assert(!roundie_elf_service_add(ABI4_TEST_SERVICE, 0, 0, &abi4_test_table, &abi4_test_ops));
    /* Outside a callback of the instance, nothing is admitted. */
    rep_handle_t handle = 1;
    uint32_t token = 1;
    assert(roundie_elf_op_submit(status.instance, ABI4_TEST_SERVICE, &handle, &token) == REP_ERR_INVALID);
    assert(handle == 0 && token == 0);

    /* Deterministic: one per path, then STOP with a hold outstanding. */
    abi4_load(4, fixture, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING && status.error[0] == '\0');
    uint32_t *tokens = abi4_data.tokens;
    /* tokens[0] and [1] are delivered; the even one is closed in on_event
     * (hook at once), the odd one is kept until stop. */
    abi4_work(tokens[0], 0);
    abi4_work(tokens[1], 0);
    roundie_elf_step(esp_timer_get_time());
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_calls[2] == 2 && abi4_released[tokens[0]] + abi4_released[tokens[1]] == 1);
    abi4_work(tokens[2], 0);                            /* READY, undelivered at stop: hook */
    bool detached = true;
    assert(roundie_elf_op_begin(tokens[3], &detached) == REP_OK && !detached); /* RUNNING at stop */
    /* tokens[4..7] stay PENDING: detached at stop, still run (section 8.3). */
    control_step(ROUNDIE_ELF_STOP);
    assert(status.state == ROUNDIE_ELF_STOPPED && abi4_calls[5] == 1);
    assert(abi4_released[tokens[0]] == 1 && abi4_released[tokens[1]] == 1 && abi4_released[tokens[2]] == 1);
    assert(!roundie_elf_op_should_stop(tokens[3])); /* detached, not cancelled */
    abi4_finish(tokens[3], REP_OK);
    for (uint32_t i = 4; i < ABI4_OPS; i++) {
        assert(roundie_elf_op_begin(tokens[i], &detached) == REP_OK && detached);
        abi4_finish(tokens[i], REP_OK);
    }
    /* on_stop's detached submission: begun as detached, freed by the worker. */
    assert(status.detached_submitted == 1);
    assert(roundie_elf_op_begin(abi4_data.late[0], &detached) == REP_OK && detached);
    abi4_finish(abi4_data.late[0], REP_OK);
    assert(abi4_worker_freed[abi4_data.late[0]] == 1 && abi4_released[abi4_data.late[0]] == 0);
    abi4_freed_once();
    /* Section 8.4 step 6: unload waits up to T_ack for the hold. */
    assert(roundie_elf_control(generation, ROUNDIE_ELF_UNLOAD) == ESP_OK);
    roundie_elf_step(esp_timer_get_time());
    assert(status.state == ROUNDIE_ELF_UNLOADING && strcmp(status.error, "ack-pending") == 0);
    assert(abi4_calls[6] == 0 && status.holds == 1 && !roundie_elf_prepare());
    mock_clock += CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US;
    roundie_elf_step(esp_timer_get_time());
    assert(status.state == ROUNDIE_ELF_UNLOAD_BLOCKED && strcmp(status.error, "unload-blocked") == 0);
    unsigned blocked = status.unload_blocked;
    assert(blocked >= 1);
    /* Quarantine: no destroy, no free, no launch, the image stays loaded. */
    size_t quarantined = live_bytes;
    for (unsigned i = 0; i < 5; i++) {
        mock_clock += 100000;
        roundie_elf_step(esp_timer_get_time());
    }
    assert(status.state == ROUNDIE_ELF_UNLOAD_BLOCKED && abi4_calls[6] == 0 && live_bytes == quarantined);
    assert(quarantined != 0 && loader_initialized && !roundie_elf_prepare());
    assert(roundie_elf_control(generation, ROUNDIE_ELF_UNLOAD) == ESP_ERR_INVALID_STATE);
    assert(!roundie_elf_hold_acquire(generation));
    roundie_elf_hold_release(generation + 1U); /* another id: ignored */
    roundie_elf_step(esp_timer_get_time());
    assert(status.state == ROUNDIE_ELF_UNLOAD_BLOCKED);
    /* The late release finishes the unload. */
    roundie_elf_hold_release(generation);
    roundie_elf_hold_release(generation); /* extra: ignored */
    mock_clock += 50000;
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_calls[6] == 1 && status.unload_blocked == blocked && status.holds == 0);
    /* on_destroy's detached submission outlives the unload and reaches nobody. */
    assert(status.detached_submitted == 2 && rep4_core_op_state(&core4, abi4_data.late[1]) == REP4_OP_DETACHED);
    /* T_ack measured from the first wait to the release, quarantine included. */
    uint32_t blocked_wait = (uint32_t)CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US + 5U * 100000U + 50000U;
    /* esp_timer_get_time() advances 1 ms per call: allow 20 calls. */
    assert(status.ack_wait_us >= blocked_wait && status.ack_wait_us < blocked_wait + 20000U);
    assert(status.ack_wait_max_us == status.ack_wait_us);
    blocked_wait = status.ack_wait_us;
    abi4_unloaded(generation);
    abi4_work(abi4_data.late[1], 0);
    assert(abi4_worker_freed[abi4_data.late[1]] == 1 && rep4_core_op_count(&core4) == 0);

    /* A hold released within T_ack: an ordinary unload. */
    abi4_load(4, fixture, fixture_size);
    generation = status.instance;
    assert(status.unload_blocked == blocked);
    control_step(ROUNDIE_ELF_STOP);
    assert(roundie_elf_control(generation, ROUNDIE_ELF_UNLOAD) == ESP_OK);
    roundie_elf_step(esp_timer_get_time());
    assert(status.state == ROUNDIE_ELF_UNLOADING && abi4_calls[6] == 0);
    mock_clock += 30000;
    roundie_elf_hold_release(generation);
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_calls[6] == 1 && status.error[0] == '\0');
    assert(status.ack_wait_us >= 30000U && status.ack_wait_us < 50000U);
    assert(status.ack_wait_max_us == blocked_wait); /* the maximum stays */
    abi4_unloaded(generation);
    for (uint32_t i = 0; i < ABI4_OPS; i++) {
        abi4_work(abi4_data.tokens[i], 0); /* detached: they still run, results to nobody */
    }
    abi4_work(abi4_data.late[0], 0);
    abi4_work(abi4_data.late[1], 0);
    abi4_freed_once();

    /* Real interleavings: a worker thread against delivery, STOP and unload. */
    for (unsigned round = 0; round < 300; round++) {
        abi4_load(5, fixture, fixture_size);
        generation = status.instance;
        abi4_race_t race;
        memcpy(race.tokens, abi4_data.tokens, sizeof(race.tokens));
        race.seed = round * 2654435761U + 1U;
        pthread_t worker;
        assert(pthread_create(&worker, NULL, abi4_race_worker, &race) == 0);
        for (unsigned i = 0; i < round % 7U; i++) {
            roundie_elf_step(esp_timer_get_time());
        }
        if ((round & 1U) == 0) {
            control_step(ROUNDIE_ELF_STOP);
        }
        assert(roundie_elf_control(generation, ROUNDIE_ELF_UNLOAD) == ESP_OK);
        roundie_elf_step(esp_timer_get_time());
        assert(pthread_join(worker, NULL) == 0);
        abi4_unloaded(generation);
        abi4_freed_once();
    }
    puts("ABI4 operations: cancel/detach/retire, T_ack, UNLOAD_BLOCKED quarantine, 300 worker races PASS; host only");

    /* Section 9.4: batched delivery within CONFIG_ROUNDIE_REP4_BATCH_US, wake
     * on completion, hold release and control, and the executor's wait hint. */
    int64_t saved_step = mock_step;
    mock_step = 0;
    abi4_load(5, fixture, fixture_size);
    generation = status.instance;
    unsigned gives = wake_gives;
    for (uint32_t i = 0; i < ABI4_OPS; i++) {
        abi4_work(abi4_data.tokens[i], 0);
    }
    assert(wake_gives == gives + ABI4_OPS);
    assert(roundie_elf_step(esp_timer_get_time()) == ROUNDIE_ELF_WAIT_NONE);
    assert(abi4_calls[2] == ABI4_OPS && status.batches_cut == 0); /* one step, one batch */
    assert(roundie_elf_step(esp_timer_get_time()) == ROUNDIE_ELF_WAIT_NONE);
    gives = wake_gives;
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(wake_gives == gives + 1U);
    abi4_unloaded(generation);
    abi4_freed_once();

    /* Slow callbacks: the batch ends once its budget is used; hint 0. */
    abi4_load(5, fixture, fixture_size);
    generation = status.instance;
    for (uint32_t i = 0; i < ABI4_OPS; i++) {
        abi4_work(abi4_data.tokens[i], 0);
    }
    abi4_event_cost_us = CONFIG_ROUNDIE_REP4_BATCH_US / 2 + 1;
    assert(roundie_elf_step(esp_timer_get_time()) == 0);
    assert(abi4_calls[2] == 2 && status.batches_cut == 1);
    assert(roundie_elf_step(esp_timer_get_time()) == 0);
    assert(abi4_calls[2] == 4 && status.batches_cut == 2);
    /* A control request ends the batch at once; the control comes next. */
    abi4_control_in_event = true;
    assert(roundie_elf_step(esp_timer_get_time()) == ROUNDIE_ELF_WAIT_SHORT_US);
    assert(abi4_calls[2] == 5 && !abi4_control_in_event);
    roundie_elf_step(esp_timer_get_time());
    assert(status.state == ROUNDIE_ELF_SUSPENDED && abi4_calls[3] == 1);
    abi4_event_cost_us = 0;
    /* Completions survive the interruption and the suspension: none lost. */
    control_step(ROUNDIE_ELF_RESUME);
    assert(status.state == ROUNDIE_ELF_RUNNING);
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_calls[2] == ABI4_OPS);
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    abi4_freed_once();
    mock_step = saved_step;
    puts("ABI4 executor: batching within budget, cut by budget and control, wake hints PASS; host only");
}

/* ---- section 12.12: the storage service with its worker ---- */

static void storage_reset(unsigned plan)
{
    storage_plan = plan;
    storage_count = 0;
    storage_completed = 0;
    storage_back_length = 0;
    memset(storage_status, 0, sizeof(storage_status));
    memset(storage_done, 0, sizeof(storage_done));
    memset(storage_back, 0, sizeof(storage_back));
}

/* The executor and io_worker in turn until nothing is left to do. */
static void storage_drive(void)
{
    for (unsigned round = 0; round < 32; round++) {
        while (roundie_elf_storage4_poll()) {
        }
        roundie_elf_step(esp_timer_get_time());
    }
}

/* Contents of a file in directory, or -1 when it is absent. */
static long storage_file(const char *directory, const char *name, char *out, size_t capacity)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", directory, name);
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return -1;
    }
    size_t length = fread(out, 1, capacity, file);
    fclose(file);
    return (long)length;
}

static unsigned storage_entries(const char *directory)
{
    DIR *listing = opendir(directory);
    if (listing == NULL) {
        return 0;
    }
    unsigned count = 0;
    struct dirent *entry;
    while ((entry = readdir(listing)) != NULL) {
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            count++;
        }
    }
    closedir(listing);
    return count;
}

/* Unloads, then lets io_worker drain what the stop left queued: each such
 * job is refused by op_begin and freed. Returns how many there were. */
static unsigned storage_unload(uint32_t generation)
{
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    unsigned drained = 0;
    while (roundie_elf_storage4_poll()) {
        drained++;
    }
    return drained;
}

#ifdef TEST_ELF_WRAP_IO
/* Linked with --wrap=roundie_io_opendir: an armed hold (1) stops the worker
 * inside its quota scan (2) until the test releases it (3), so a cancel can
 * arrive while the job is RUNNING and before anything was written. */
static atomic_int storage_hold;
DIR *__real_roundie_io_opendir(const char *path);
DIR *__wrap_roundie_io_opendir(const char *path)
{
    int armed = 1;
    if (atomic_compare_exchange_strong(&storage_hold, &armed, 2)) {
        while (atomic_load(&storage_hold) != 3) {
            sched_yield();
        }
    }
    return __real_roundie_io_opendir(path);
}

/* STORAGE_PUBLISH: holds the worker after it published its second
 * completion (the read), before it returns to storage4.c. */
static atomic_int storage_publish_hold;
static unsigned storage_publish_calls;
int32_t __real_roundie_elf_op_finish(uint32_t token, int32_t result, uint32_t revision, const void *payload,
                                     uint32_t length);
int32_t __wrap_roundie_elf_op_finish(uint32_t token, int32_t result, uint32_t revision, const void *payload,
                                     uint32_t length)
{
    int32_t finished = __real_roundie_elf_op_finish(token, result, revision, payload, length);
    if (atomic_load(&storage_publish_hold) == 1) {
        storage_publish_calls++;
        if (storage_publish_calls == 2U) {
            atomic_store(&storage_publish_hold, 2);
            while (atomic_load(&storage_publish_hold) != 3) {
                sched_yield();
            }
        }
    }
    return finished;
}

static void *storage_poll_twice(void *argument)
{
    (void)argument;
    assert(roundie_elf_storage4_poll());
    assert(roundie_elf_storage4_poll());
    return NULL;
}

static void *storage_poll_once(void *argument)
{
    (void)argument;
    assert(roundie_elf_storage4_poll());
    return NULL;
}
#endif

typedef struct {
    atomic_bool stop;
    unsigned ran;
} storage_worker_t;

static void *storage_worker(void *argument)
{
    storage_worker_t *worker = argument;
    while (!atomic_load(&worker->stop)) {
        if (roundie_elf_storage4_poll()) {
            worker->ran++;
        }
    }
    return NULL;
}

static void power_reset(unsigned plan)
{
    power_plan = plan;
    power_action = POWER_ACT_NONE;
    power_app = NULL;
    memset(power_events, 0, sizeof(power_events));
    power_event_count = 0;
    power_read_status = 1;
    power_subscribed = 0;
}

static roundie_elf_power_sample_t power_sample(uint16_t percent, uint16_t voltage_mv, int64_t sampled_us)
{
    roundie_elf_power_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.answered = true;
    sample.present = true;
    sample.percent_valid = true;
    sample.percent = percent;
    sample.voltage_valid = true;
    sample.voltage_mv = voltage_mv;
    sample.current_valid = true;
    sample.current_ma = -50;
    sample.sampled_us = sampled_us;
    return sample;
}

static rep_power_battery_event_t power_payload(uint32_t index)
{
    rep_power_battery_event_t payload;
    assert(index < power_event_count);
    memcpy(&payload, power_events[index].data, sizeof(payload));
    return payload;
}

/* The steps between two samples: everything queued is delivered. */
static void power_drive(void)
{
    for (unsigned round = 0; round < 4; round++) {
        roundie_elf_step(esp_timer_get_time());
    }
}

static void abi4_lease_tests(const unsigned char *declared);
static void abi4_display_tests(void);
static void abi4_motion_tests(void);
static void abi4_audio_tests(void);
static void abi4_audio_in_tests(void);

/* Section 12.10 through the manager: declaration, arguments, first event,
 * coalescing, dead band, close, late subscription, suspend, stop, limits. */
static void abi4_power_tests(void)
{
    unsigned char *declared = malloc(fixture_size);
    assert(declared != NULL);
    memcpy(declared, fixture, fixture_size);
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(declared, fixture_size, &info, error));
    size_t offset = info.manifest_offset + sizeof(rep4_manifest_header_t) + sizeof(rep4_service_decl_t);
    rep4_service_decl_t declaration;
    memcpy(&declaration, declared + offset, sizeof(declaration));
    assert(declaration.service == REP_SVC_TIME);
    declaration.service = REP_SVC_POWER;
    memcpy(declared + offset, &declaration, sizeof(declaration));

    power_reset(POWER_UNDECLARED);
    abi4_load(7, fixture, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING && abi4_calls[1] == 1);
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);

    /* No sample yet: subscriptions open, nothing delivered. */
    power_reset(POWER_BASIC);
    abi4_load(7, declared, fixture_size);
    generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING && power_subscribed == 2);
    assert(roundie_elf_sub_count(REP_SVC_POWER, REP_POWER_TOPIC_BATTERY) == 2);
    power_drive();
    assert(power_event_count == 0);

    /* The first sample reaches both, and battery() reads the same state. */
    roundie_elf_power_sample_t sample = power_sample(60, 3900, 1000);
    uint64_t posted = (uint64_t)esp_timer_get_time();
    roundie_elf_power4_update(&sample);
    power_drive();
    assert(power_event_count == 2);
    assert(power_events[0].handle != power_events[1].handle);
    for (uint32_t i = 0; i < 2; i++) {
        rep_power_battery_event_t payload = power_payload(i);
        assert(power_events[i].handle == abi4_data.power_subs[0] || power_events[i].handle == abi4_data.power_subs[1]);
        assert((power_events[i].flags & REP_EVENT_F_COALESCED) == 0);
        assert(power_events[i].monotonic_us >= posted && power_events[i].monotonic_us != 1000);
        assert(payload.percent == 60 && payload.voltage_mv == 3900 && payload.current_ma == -50);
        assert(payload.flags == (REP_POWER_PRESENT | REP_POWER_PERCENT_VALID | REP_POWER_VOLTAGE_VALID |
                                 REP_POWER_CURRENT_VALID));
    }
    uint32_t revision = power_events[0].revision;
    assert(power_read_status == REP_OK && abi4_data.battery.revision == revision);
    assert(abi4_data.battery.percent == 60 && abi4_data.battery.sampled_us == 1000);

    /* Inside the dead band: no event, but battery() has the new sample. */
    sample = power_sample(60, 3910, 2000);
    roundie_elf_power4_update(&sample);
    power_drive();
    assert(power_event_count == 2);

    /* Two changes before a step: one coalesced event each, the latest. The
     * application closes the second subscription while handling it. */
    sample = power_sample(59, 3910, 3000);
    roundie_elf_power4_update(&sample);
    sample = power_sample(58, 3910, 4000);
    roundie_elf_power4_update(&sample);
    power_action = POWER_ACT_CLOSE_SECOND;
    power_drive();
    assert(power_event_count == 3 || power_event_count == 4);
    assert(power_payload(2).percent == 58 && (power_events[2].flags & REP_EVENT_F_COALESCED) != 0);
    assert(power_events[2].revision == revision + 2 && power_events[2].monotonic_us >= posted);
    if (power_event_count == 4) {
        /* Closed after it was taken from the queue: the other one's event. */
        assert(power_events[3].handle != power_events[2].handle && power_payload(3).percent == 58);
    }
    assert(roundie_elf_sub_count(REP_SVC_POWER, REP_POWER_TOPIC_BATTERY) == 1);
    uint32_t before = power_event_count;

    /* Closed: only the first receives. A late subscription gets the current
     * state at once, without a new sample. */
    sample = power_sample(57, 3910, 5000);
    roundie_elf_power4_update(&sample);
    power_action = POWER_ACT_SUBSCRIBE;
    power_drive();
    assert(power_event_count == before + 2);
    assert(power_events[before].handle == abi4_data.power_subs[0] && power_payload(before).percent == 57);
    assert(power_events[before + 1].handle == abi4_data.power_subs[2] && power_payload(before + 1).percent == 57);
    assert(power_events[before + 1].revision == power_events[before].revision);

    /* Suspended: the latest update waits and arrives with F_GAP. */
    control_step(ROUNDIE_ELF_SUSPEND);
    before = power_event_count;
    sample = power_sample(56, 3910, 6000);
    roundie_elf_power4_update(&sample);
    sample = power_sample(55, 3910, 7000);
    roundie_elf_power4_update(&sample);
    power_drive();
    assert(power_event_count == before);
    control_step(ROUNDIE_ELF_RESUME);
    power_drive();
    assert(power_event_count == before + 2);
    for (uint32_t i = before; i < before + 2; i++) {
        assert(power_payload(i).percent == 55 && (power_events[i].flags & REP_EVENT_F_GAP) != 0);
    }

    /* The chip stops answering: reported as unavailable, no event. */
    roundie_elf_power_sample_t lost;
    memset(&lost, 0, sizeof(lost));
    before = power_event_count;
    roundie_elf_power4_update(&lost);
    power_drive();
    assert(power_event_count == before);
    sample = power_sample(55, 3910, 8000);
    roundie_elf_power4_update(&sample);
    power_drive();
    assert(power_event_count == before + 2 && power_read_status == REP_OK);

    /* Stop: on_stop sees them closed; nothing is left behind. */
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(power_read_status == REP_OK && abi4_data.battery.percent == 55);
    abi4_unloaded(generation);
    before = power_event_count;
    sample = power_sample(40, 3800, 9000);
    roundie_elf_power4_update(&sample);
    power_drive();
    assert(power_event_count == before);

    /* Limits: REP4_SUB_SLOTS subscriptions; a closed one can be reopened.
     * Each first event carries the current state. */
    power_reset(POWER_LIMIT);
    abi4_load(7, declared, fixture_size);
    generation = status.instance;
    assert(power_subscribed == REP4_SUB_SLOTS);
    power_drive();
    assert(power_event_count == REP4_SUB_SLOTS && power_payload(0).percent == 40);
    roundie_elf_status_t result;
    roundie_elf_status(&result);
    assert(result.resources_outstanding == power_outstanding + REP4_SUB_SLOTS); /* one closed, one reopened */
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    abi4_lease_tests(declared);
    free(declared);
    abi4_display_tests();
    abi4_motion_tests();
    abi4_audio_tests();
    abi4_audio_in_tests();
}

/* The timer fires and on_event runs the action. */
static void lease_run(unsigned action)
{
    lease_action = action;
    mock_clock += 200000;
    power_drive();
    assert(lease_action == LEASE_ACT_NONE);
}

/* E5b.2: roundie_elf_power4_set_gui_wake(); a grant wakes the GUI. */
static unsigned lease_gui_wakes;

static void lease_gui_wake(void)
{
    lease_gui_wakes++;
}

static roundie_elf_power_effects_t lease_poll(uint8_t user_brightness)
{
    roundie_elf_power_effects_t effects;
    memset(&effects, 0xA5, sizeof(effects));
    roundie_elf_power4_poll(esp_timer_get_time(), user_brightness, &effects);
    return effects;
}

/* The end delivered at `index`: on which lease, with what. */
static void lease_check_end(uint32_t index, uint32_t kind, int32_t status, uint16_t reason)
{
    assert(index < lease_end_count);
    const rep_event_v4_t *event = &lease_ends[index];
    rep_power_lease_end_t payload;
    memcpy(&payload, event->data, sizeof(payload));
    assert(event->service == REP_SVC_POWER && event->handle == abi4_data.leases[kind - 1]);
    assert(event->status == status && payload.kind == kind && payload.reason == reason && payload.reserved == 0);
}

/* Section 11 through the manager: arguments, release, user revocation and
 * denial, a new instance, expiry, battery policy, suspend, stop. */
static void abi4_lease_tests(const unsigned char *declared)
{
    power_reset(POWER_LEASE);
    lease_end_count = 0;
    lease_gui_wakes = 0;
    roundie_elf_power4_set_gui_wake(lease_gui_wake);
    abi4_load(7, declared, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING);
    assert(lease_gui_wakes == 2); /* keep-on and brightness granted at start */
    roundie_elf_status_t result;
    roundie_elf_status(&result);
    uint32_t outstanding = result.resources_outstanding;
    roundie_elf_power_effects_t effects = lease_poll(50);
    assert(effects.keep_on && effects.brightness_set && effects.brightness == 70);

    /* Closed by the application: no event, the next one granted at once. */
    lease_run(LEASE_ACT_CLOSE_KEEP);
    assert(lease_results[0] == REP_ERR_STALE && lease_results[1] == REP_OK);
    assert(lease_gui_wakes == 3); /* the new keep-on */
    roundie_elf_status(&result);
    assert(result.resources_outstanding == outstanding);
    effects = lease_poll(50);
    assert(effects.keep_on && lease_end_count == 0);
    /* Closed and nothing else: the GUI's next poll drops its effect. */
    lease_run(LEASE_ACT_CLOSE_BRIGHT);
    effects = lease_poll(50);
    assert(effects.keep_on && !effects.brightness_set && lease_end_count == 0);
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_ERR_BUSY && lease_results[1] == REP_OK);

    /* The user turns the screen off: keep-on ends and is denied after. */
    roundie_elf_power4_user(esp_timer_get_time(), ROUNDIE_ELF_USER_SCREEN_OFF);
    power_drive();
    assert(lease_end_count == 1);
    lease_check_end(0, REP_POWER_LEASE_KEEP_SCREEN_ON, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_USER);
    effects = lease_poll(50);
    assert(!effects.keep_on && effects.brightness_set && effects.brightness == 70);
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_ERR_DENIED && lease_results[1] == REP_ERR_BUSY);
    assert(lease_gui_wakes == 4); /* only grants wake: brightness earlier, not these refusals */
    roundie_elf_status(&result);
    assert(result.resources_outstanding == outstanding - 1);

    /* The user changes the brightness: the brightness lease ends likewise. */
    effects = lease_poll(60);
    power_drive();
    assert(lease_end_count == 2 && !effects.brightness_set);
    lease_check_end(1, REP_POWER_LEASE_BRIGHTNESS, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_USER);
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_ERR_DENIED && lease_results[1] == REP_ERR_DENIED);
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);

    /* A new instance is not denied (on_start acquires both). Renewed before
     * the grant period ends; expired after it. */
    power_reset(POWER_LEASE);
    lease_end_count = 0;
    abi4_load(7, declared, fixture_size);
    generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING);
    mock_clock += 100000000;
    lease_run(LEASE_ACT_RENEW);
    assert(lease_results[0] == REP_OK && lease_results[1] == REP_OK);
    effects = lease_poll(60);
    assert(effects.keep_on && effects.brightness == 70 && lease_end_count == 0);
    mock_clock += (int64_t)REP_POWER_LEASE_GRANT_US;
    effects = lease_poll(60);
    power_drive();
    assert(!effects.keep_on && !effects.brightness_set && lease_end_count == 2);
    lease_check_end(0, REP_POWER_LEASE_KEEP_SCREEN_ON, REP_ERR_TIMEOUT, REP_POWER_LEASE_EXPIRED);
    lease_check_end(1, REP_POWER_LEASE_BRIGHTNESS, REP_ERR_TIMEOUT, REP_POWER_LEASE_EXPIRED);

    /* Low battery, not charging: keep-on ends, brightness held at the
     * user's level; critical: everything ends and is refused. */
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_OK && lease_results[1] == REP_OK);
    roundie_elf_power_sample_t sample = power_sample(10, 3600, 1000);
    roundie_elf_power4_update(&sample);
    effects = lease_poll(60);
    power_drive();
    assert(!effects.keep_on && effects.brightness_set && effects.brightness == 60 && lease_end_count == 3);
    lease_check_end(2, REP_POWER_LEASE_KEEP_SCREEN_ON, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_BATTERY);
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_ERR_UNAVAILABLE && lease_results[1] == REP_ERR_BUSY);
    sample = power_sample(3, 3400, 2000);
    roundie_elf_power4_update(&sample);
    effects = lease_poll(60);
    power_drive();
    assert(!effects.brightness_set && lease_end_count == 4);
    lease_check_end(3, REP_POWER_LEASE_BRIGHTNESS, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_BATTERY);
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_ERR_UNAVAILABLE && lease_results[1] == REP_ERR_UNAVAILABLE);
    sample = power_sample(60, 3900, 3000);
    roundie_elf_power4_update(&sample);

    /* Suspend ends both; the ends arrive after resume. */
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_OK && lease_results[1] == REP_OK);
    control_step(ROUNDIE_ELF_SUSPEND);
    effects = lease_poll(60);
    assert(!effects.keep_on && !effects.brightness_set);
    control_step(ROUNDIE_ELF_RESUME);
    power_drive();
    assert(lease_end_count == 6);
    for (uint32_t i = 4; i < 6; i++) {
        uint32_t kind = lease_ends[i].handle == abi4_data.leases[0] ? REP_POWER_LEASE_KEEP_SCREEN_ON
                                                                   : REP_POWER_LEASE_BRIGHTNESS;
        lease_check_end(i, kind, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_SUSPENDED);
    }

    /* Stop: on_stop sees them closed, no end is delivered, nothing is left. */
    lease_run(LEASE_ACT_ACQUIRE);
    assert(lease_results[0] == REP_OK && lease_results[1] == REP_OK);
    control_step(ROUNDIE_ELF_UNLOAD);
    /* Ended at stop, not left for the GUI's next poll. */
    assert(rep4_core_op_count(&core4) == 0);
    abi4_unloaded(generation);
    assert(lease_end_count == 6);
    effects = lease_poll(60);
    assert(!effects.keep_on && !effects.brightness_set);    puts("ABI4 power leases: arguments, release, user denial, expiry, battery, suspend, stop PASS; host only");
}

static rep_display_state_event_t display_payload(uint32_t index)
{
    rep_display_state_event_t payload;
    assert(index < display_event_count);
    memcpy(&payload, display_events[index].data, sizeof(payload));
    return payload;
}

/* Section 12.3 through the manager: declaration, geometry, state before and
 * after the first report, changes, coalescing, suspend, stop, late start. */
static void abi4_display_tests(void)
{
    unsigned char *declared = malloc(fixture_size);
    assert(declared != NULL);
    memcpy(declared, fixture, fixture_size);
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(declared, fixture_size, &info, error));
    size_t offset = info.manifest_offset + sizeof(rep4_manifest_header_t) + sizeof(rep4_service_decl_t);
    rep4_service_decl_t declaration;
    memcpy(&declaration, declared + offset, sizeof(declaration));
    assert(declaration.service == REP_SVC_TIME);
    declaration.service = REP_SVC_DISPLAY;
    memcpy(declared + offset, &declaration, sizeof(declaration));

    display_late = false;
    display_event_count = 0;
    abi4_load(8, declared, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING);
    power_drive();
    assert(display_event_count == 0);

    /* The first report reaches the subscription; state() agrees. */
    uint64_t posted = (uint64_t)esp_timer_get_time();
    roundie_elf_display4_set(true, 60, false, false);
    power_drive();
    assert(display_event_count == 1 && display_read_status == REP_OK);
    rep_display_state_event_t payload = display_payload(0);
    assert(payload.state == REP_DISPLAY_ON && payload.brightness == 60 && payload.flags == 0 && payload.reserved == 0);
    assert(display_events[0].monotonic_us >= posted && (display_events[0].flags & REP_EVENT_F_COALESCED) == 0);
    uint32_t revision = display_events[0].revision;
    assert(abi4_data.display_state.revision == revision && abi4_data.display_state.state == REP_DISPLAY_ON);
    assert(abi4_data.display_state.brightness == 60 && abi4_data.display_state.changed_us >= posted);

    /* The same state again: no event. Leases' flags: an event. */
    roundie_elf_display4_set(true, 60, false, false);
    power_drive();
    assert(display_event_count == 1);
    roundie_elf_display4_set(true, 60, true, true);
    power_drive();
    assert(display_event_count == 2 && display_payload(1).flags == (REP_DISPLAY_KEPT_ON | REP_DISPLAY_LEASED_BRIGHTNESS));
    assert(display_events[1].revision == revision + 1);

    /* Two changes before a step: one coalesced event, the latest. Off
     * reports no brightness. */
    roundie_elf_display4_set(false, 60, false, false);
    roundie_elf_display4_set(true, 80, false, false);
    power_drive();
    assert(display_event_count == 3 && (display_events[2].flags & REP_EVENT_F_COALESCED) != 0);
    assert(display_payload(2).state == REP_DISPLAY_ON && display_payload(2).brightness == 80);
    assert(display_events[2].revision == revision + 3);

    /* Suspended: the latest waits and comes with F_GAP. */
    control_step(ROUNDIE_ELF_SUSPEND);
    roundie_elf_display4_set(false, 80, false, false);
    power_drive();
    assert(display_event_count == 3);
    control_step(ROUNDIE_ELF_RESUME);
    power_drive();
    assert(display_event_count == 4 && (display_events[3].flags & REP_EVENT_F_GAP) != 0);
    assert(display_payload(3).state == REP_DISPLAY_OFF && display_payload(3).brightness == 0);

    /* Stop: on_stop sees it closed; state stays readable; nothing left. */
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(display_read_status == REP_OK && abi4_data.display_state.state == REP_DISPLAY_OFF);
    abi4_unloaded(generation);
    roundie_elf_display4_set(true, 80, false, false);
    power_drive();
    assert(display_event_count == 4);

    /* A later instance gets the current state at once. */
    display_late = true;
    display_event_count = 0;
    abi4_load(8, declared, fixture_size);
    generation = status.instance;
    power_drive();
    assert(display_event_count == 1 && display_payload(0).state == REP_DISPLAY_ON);
    assert(display_payload(0).brightness == 80);
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    free(declared);
    puts("ABI4 display: geometry, state, events, coalescing, suspend, stop PASS; host only");
}

static roundie_elf_motion_sample_t motion_sample(int16_t z, int64_t when)
{
    roundie_elf_motion_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.accel_valid = true;
    sample.gyro_valid = true;
    sample.accel_mg[0] = 3;
    sample.accel_mg[1] = -4;
    sample.accel_mg[2] = z;
    sample.gyro_ddps[0] = 11;
    sample.gyro_ddps[1] = -12;
    sample.gyro_ddps[2] = 13;
    sample.sampled_us = when;
    return sample;
}

static rep_motion_sample_event_t motion_payload(uint32_t index)
{
    rep_motion_sample_event_t payload;
    assert(index < motion_event_count);
    memcpy(&payload, motion_events[index].data, sizeof(payload));
    return payload;
}

/* Section 12.9 through the manager: declaration, arguments, demand, samples,
 * coalescing, suspend and gap, close and reuse, stop. */
static void abi4_motion_tests(void)
{
    unsigned char *declared = malloc(fixture_size);
    assert(declared != NULL);
    memcpy(declared, fixture, fixture_size);
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(declared, fixture_size, &info, error));
    size_t offset = info.manifest_offset + sizeof(rep4_manifest_header_t) + sizeof(rep4_service_decl_t);
    rep4_service_decl_t declaration;
    memcpy(&declaration, declared + offset, sizeof(declaration));
    assert(declaration.service == REP_SVC_TIME);
    declaration.service = REP_SVC_MOTION;
    memcpy(declared + offset, &declaration, sizeof(declaration));

    /* No subscriber: a reading goes nowhere. */
    roundie_elf_motion_sample_t sample = motion_sample(1000, 500);
    roundie_elf_motion4_update(&sample);
    motion_event_count = 0;
    abi4_load(9, declared, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING);
    power_drive();
    assert(motion_event_count == 0);

    /* A reading reaches the subscription with the granted sensor only. */
    sample = motion_sample(1000, 1000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 1 && motion_latest_status == REP_OK);
    rep_motion_sample_event_t payload = motion_payload(0);
    assert(payload.flags == REP_MOTION_ACCEL_VALID && payload.period_us == 20000);
    assert(payload.accel_mg[0] == 3 && payload.accel_mg[1] == -4 && payload.accel_mg[2] == 1000);
    assert(payload.gyro_ddps[0] == 0 && payload.gyro_ddps[1] == 0 && payload.gyro_ddps[2] == 0);
    assert(motion_events[0].monotonic_us == 1000 && (motion_events[0].flags & REP_EVENT_F_COALESCED) == 0);
    uint32_t revision = motion_events[0].revision;
    assert(abi4_data.motion_latest.sequence == revision && abi4_data.motion_latest.sampled_us == 1000);
    assert(abi4_data.motion_latest.flags == REP_MOTION_ACCEL_VALID && abi4_data.motion_latest.period_us == 20000);
    /* An invalid reading is no sample. */
    sample.accel_valid = false;
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 1);

    /* Two readings before a step: one coalesced event, the latest. */
    sample = motion_sample(990, 2000);
    roundie_elf_motion4_update(&sample);
    sample = motion_sample(980, 3000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 2 && (motion_events[1].flags & REP_EVENT_F_COALESCED) != 0);
    assert(motion_payload(1).accel_mg[2] == 980 && motion_events[1].revision == revision + 2);
    assert(motion_events[1].monotonic_us == 3000);

    /* Suspended: no demand, readings dropped; resume tells the sampler, and
     * the first new sample carries F_GAP. */
    uint32_t period = 0;
    uint32_t calls = motion_demand_calls;
    control_step(ROUNDIE_ELF_SUSPEND);
    assert(motion_demand_calls == calls + 1); /* the sensor stops now (D1) */
    assert(roundie_elf_motion4_demand(&period) == 0 && period == 0);
    sample = motion_sample(970, 4000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 2);
    calls = motion_demand_calls;
    control_step(ROUNDIE_ELF_RESUME);
    assert(motion_demand_calls == calls + 1);
    assert(roundie_elf_motion4_demand(&period) == REP_MOTION_SENSOR_ACCEL && period == 20000);
    power_drive();
    assert(motion_event_count == 2);
    sample = motion_sample(960, 5000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 3 && (motion_events[2].flags & REP_EVENT_F_GAP) != 0);
    assert(motion_payload(2).accel_mg[2] == 960);
    sample = motion_sample(950, 6000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 4 && (motion_events[3].flags & REP_EVENT_F_GAP) == 0);

    /* Close in the callback, then a new subscription with both sensors. */
    motion_close_next = true;
    sample = motion_sample(940, 7000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 5);
    assert(roundie_elf_motion4_demand(&period) == (REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO));
    assert(period == 50000);
    sample = motion_sample(930, 8000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 6 && motion_events[5].handle == abi4_data.motion_subs[0]);
    payload = motion_payload(5);
    assert(payload.flags == (REP_MOTION_ACCEL_VALID | REP_MOTION_GYRO_VALID) && payload.period_us == 50000);
    assert(payload.gyro_ddps[0] == 11 && payload.gyro_ddps[1] == -12 && payload.gyro_ddps[2] == 13);

    /* Stop: on_stop sees it closed; the sensor is no longer wanted, and the
     * sampler is told at once (D1). */
    calls = motion_demand_calls;
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(motion_latest_status == REP_ERR_UNAVAILABLE);
    assert(motion_demand_calls == calls + 1);
    abi4_unloaded(generation);
    assert(roundie_elf_motion4_demand(&period) == 0 && period == 0);
    sample = motion_sample(920, 9000);
    roundie_elf_motion4_update(&sample);
    power_drive();
    assert(motion_event_count == 6);
    free(declared);
    puts("ABI4 motion: arguments, demand, samples, coalescing, suspend gap, close, stop PASS; host only");
}

/* The audio task: a phase change of the current stream. */
static void audio_phase(uint8_t phase, uint32_t underruns)
{
    assert(mock_audio.client != NULL);
    mock_audio.client->phase(mock_audio.context, phase, underruns);
}

static rep_audio_out_state_event_t audio_state_payload(uint32_t index)
{
    rep_audio_out_state_event_t payload;
    assert(audio_events[index].payload_length == sizeof(payload));
    memcpy(&payload, audio_events[index].data, sizeof(payload));
    return payload;
}

static void abi4_audio_tests(void)
{
    unsigned char *declared = malloc(fixture_size);
    assert(declared != NULL);
    memcpy(declared, fixture, fixture_size);
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(declared, fixture_size, &info, error));
    size_t offset = info.manifest_offset + sizeof(rep4_manifest_header_t) + sizeof(rep4_service_decl_t);
    rep4_service_decl_t declaration;
    memcpy(&declaration, declared + offset, sizeof(declaration));
    assert(declaration.service == REP_SVC_TIME);
    declaration.service = REP_SVC_AUDIO_OUT;
    memcpy(declared + offset, &declaration, sizeof(declaration));
    memset(&mock_audio, 0, sizeof(mock_audio));
    mock_audio.ready = true;
    audio_event_count = 0;
    audio_session_count = 0;
    audio_action = AUDIO_ACT_NONE;

    abi4_load(10, declared, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING);
    power_drive();
    assert(audio_event_count == 0);

    /* Phase changes reach the subscription; two before a step coalesce. */
    audio_phase(ROUNDIE_PLAYBACK_PLAYING, 0);
    power_drive();
    assert(audio_event_count == 1 && audio_state_payload(0).phase == REP_AUDIO_OUT_PLAYING);
    uint32_t revision = audio_events[0].revision;
    audio_phase(ROUNDIE_PLAYBACK_UNDERRUN, 1);
    audio_phase(ROUNDIE_PLAYBACK_PAUSED, 1);
    power_drive();
    assert(audio_event_count == 2 && (audio_events[1].flags & REP_EVENT_F_COALESCED) != 0);
    assert(audio_state_payload(1).phase == REP_AUDIO_OUT_PAUSED && audio_state_payload(1).underruns == 1);
    assert(audio_events[1].revision == revision + 2);

    /* finish(): DRAINING, then DRAINED completes with REP_OK. */
    audio_action = AUDIO_ACT_FINISH;
    audio_phase(ROUNDIE_PLAYBACK_PLAYING, 1);
    power_drive();
    assert(audio_event_count == 3 && mock_audio.drained == 1 && mock_audio.handle != 0);
    audio_phase(ROUNDIE_PLAYBACK_PLAYING, 1);
    power_drive();
    assert(audio_event_count == 4 && audio_state_payload(3).phase == REP_AUDIO_OUT_DRAINING);
    audio_action = AUDIO_ACT_OPEN; /* in the completion: a new session */
    mock_audio_ended(ROUNDIE_AUDIO_END_DRAINED);
    power_drive();
    assert(audio_event_count == 5 && audio_events[4].kind == REP_EVENT_COMPLETED);
    assert(audio_events[4].status == REP_OK && audio_events[4].handle == abi4_data.audio_sessions[0]);
    rep_audio_out_end_t end = audio_end_payload(4);
    assert(end.reason == REP_AUDIO_OUT_END_DRAINED && end.underruns == 0 && end.reserved == 0);
    assert(audio_session_count == 2 && mock_audio.handle != 0);

    /* A system sound with priority: PREEMPTED, REP_ERR_UNAVAILABLE. */
    mock_audio_ended(ROUNDIE_AUDIO_END_PREEMPTED);
    power_drive();
    assert(audio_event_count == 6 && audio_events[5].status == REP_ERR_UNAVAILABLE);
    assert(audio_end_payload(5).reason == REP_AUDIO_OUT_END_PREEMPTED);
    assert(audio_events[5].handle == abi4_data.audio_sessions[1]);

    /* A codec failure: FAILED, REP_ERR_IO. The open is in on_resume. */
    audio_action = AUDIO_ACT_OPEN;
    control_step(ROUNDIE_ELF_SUSPEND);
    control_step(ROUNDIE_ELF_RESUME);
    assert(audio_session_count == 3);
    mock_audio_ended(ROUNDIE_AUDIO_END_FAILED);
    power_drive();
    assert(audio_events[audio_event_count - 1U].status == REP_ERR_IO);
    assert(audio_end_payload(audio_event_count - 1U).reason == REP_AUDIO_OUT_END_FAILED);

    /* Closing the handle: the audio task finds it dead, no completion. */
    audio_action = AUDIO_ACT_OPEN;
    control_step(ROUNDIE_ELF_SUSPEND);
    control_step(ROUNDIE_ELF_RESUME);
    assert(audio_session_count == 4);
    uint32_t events = audio_event_count;
    audio_action = AUDIO_ACT_CLOSE;
    audio_phase(ROUNDIE_PLAYBACK_PLAYING, 0);
    power_drive();
    assert(audio_event_count == events + 1);
    assert(!mock_audio.client->alive(mock_audio.context));
    mock_audio_ended(ROUNDIE_AUDIO_END_CLOSED);
    power_drive();
    assert(audio_event_count == events + 1 && mock_audio.handle == 0);

    /* Suspend ends the session (SUSPENDED); the completion waits for resume. */
    audio_action = AUDIO_ACT_OPEN;
    control_step(ROUNDIE_ELF_SUSPEND);
    control_step(ROUNDIE_ELF_RESUME);
    assert(audio_session_count == 5);
    events = audio_event_count;
    control_step(ROUNDIE_ELF_SUSPEND);
    assert(mock_audio.handle == 0 && mock_audio.last_reason == (REP4_AUDIO_END_SERVICE | REP_AUDIO_OUT_END_SUSPENDED));
    audio_action = AUDIO_ACT_OPEN;
    control_step(ROUNDIE_ELF_RESUME);
    power_drive();
    assert(audio_event_count == events + 1 && audio_events[events].status == REP_ERR_UNAVAILABLE);
    assert(audio_events[events].handle == abi4_data.audio_sessions[4]);
    assert(audio_end_payload(events).reason == REP_AUDIO_OUT_END_SUSPENDED);
    assert(audio_session_count == 6 && mock_audio.handle != 0);

    /* Stop: the stream ends; nothing refers to the application afterwards. */
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    assert(mock_audio.handle == 0 && mock_audio.client == NULL);
    assert(roundie_elf_sub_count(REP_SVC_AUDIO_OUT, REP_AUDIO_OUT_TOPIC_STATE) == 0);
    free(declared);
    puts("ABI4 audio_out: arguments, busy, writes, state events, drain, preemption, failure, close, suspend, "
         "stop PASS; host only");
}

/* The capture task: a chunk of the current session. */
static void input_chunk(uint32_t frames, uint32_t overruns)
{
    assert(mock_capture.client != NULL);
    roundie_audio_capture_info_t chunk;
    memset(&chunk, 0, sizeof(chunk));
    chunk.frames = frames;
    chunk.overruns = overruns;
    chunk.buffered = 512;
    chunk.peak[0] = 300;
    chunk.peak[1] = 7;
    chunk.running = true;
    mock_capture.client->chunk(mock_capture.context, &chunk);
}

static rep_audio_in_level_event_t input_level_payload(uint32_t index)
{
    rep_audio_in_level_event_t payload;
    assert(input_events[index].payload_length == sizeof(payload));
    memcpy(&payload, input_events[index].data, sizeof(payload));
    return payload;
}

static rep_audio_in_end_t input_end_payload(uint32_t index)
{
    rep_audio_in_end_t end;
    assert(input_events[index].payload_length == sizeof(end));
    memcpy(&end, input_events[index].data, sizeof(end));
    return end;
}

static void abi4_audio_in_tests(void)
{
    unsigned char *declared = malloc(fixture_size);
    assert(declared != NULL);
    memcpy(declared, fixture, fixture_size);
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(declared, fixture_size, &info, error));
    size_t offset = info.manifest_offset + sizeof(rep4_manifest_header_t) + sizeof(rep4_service_decl_t);
    rep4_service_decl_t declaration;
    memcpy(&declaration, declared + offset, sizeof(declaration));
    assert(declaration.service == REP_SVC_TIME);
    declaration.service = REP_SVC_AUDIO_IN;
    memcpy(declared + offset, &declaration, sizeof(declaration));
    memset(&mock_capture, 0, sizeof(mock_capture));
    mock_capture.ready = true;
    input_event_count = 0;
    input_session_count = 0;
    input_action = INPUT_ACT_NONE;

    /* Without MIC in the manifest: the table is refused (section 7.3). */
    input_denied = true;
    abi4_load(11, declared, fixture_size);
    assert(status.state == ROUNDIE_ELF_RUNNING && mock_capture.opens == 0);
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(status.instance);
    input_denied = false;

    rep4_manifest_header_t header;
    memcpy(&header, declared + info.manifest_offset, sizeof(header));
    assert(header.permissions == 0);
    header.permissions = REP_PERMISSION_MIC;
    memcpy(declared + info.manifest_offset, &header, sizeof(header));
    abi4_load(11, declared, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING);
    power_drive();
    assert(input_event_count == 0);

    /* Chunks reach the subscription; two before a step coalesce. */
    input_chunk(256, 0);
    power_drive();
    assert(input_event_count == 1 && input_level_payload(0).frames == 256);
    assert(input_level_payload(0).peak[0] == 300 && input_level_payload(0).buffered_bytes == 512);
    uint32_t revision = input_events[0].revision;
    input_chunk(512, 0);
    input_chunk(768, 1);
    power_drive();
    assert(input_event_count == 2 && (input_events[1].flags & REP_EVENT_F_COALESCED) != 0);
    assert(input_level_payload(1).frames == 768 && input_level_payload(1).overruns == 1);
    assert(input_events[1].revision == revision + 2);

    /* A codec failure: FAILED, REP_ERR_IO, with the session's counts; a
     * new session from the completion. */
    mock_capture.frames = 1024;
    mock_capture.overruns = 1;
    input_action = INPUT_ACT_OPEN;
    mock_capture_ended(ROUNDIE_AUDIO_END_FAILED);
    power_drive();
    assert(input_event_count == 3 && input_events[2].kind == REP_EVENT_COMPLETED);
    assert(input_events[2].status == REP_ERR_IO && input_events[2].handle == abi4_data.input_sessions[0]);
    rep_audio_in_end_t end = input_end_payload(2);
    assert(end.reason == REP_AUDIO_IN_END_FAILED && end.overruns == 1 && end.frames == 1024 && end.reserved == 0);
    assert(input_session_count == 2 && mock_capture.handle != 0);

    /* Closing the handle: the capture task finds it dead, no completion. */
    uint32_t events = input_event_count;
    input_action = INPUT_ACT_CLOSE;
    input_chunk(256, 0);
    power_drive();
    assert(input_event_count == events + 1);
    assert(!mock_capture.client->alive(mock_capture.context));
    mock_capture_ended(ROUNDIE_AUDIO_END_CLOSED);
    power_drive();
    assert(input_event_count == events + 1 && mock_capture.handle == 0);

    /* Suspend ends the session (SUSPENDED); the completion waits for resume. */
    input_action = INPUT_ACT_OPEN;
    control_step(ROUNDIE_ELF_SUSPEND);
    control_step(ROUNDIE_ELF_RESUME);
    assert(input_session_count == 3);
    events = input_event_count;
    control_step(ROUNDIE_ELF_SUSPEND);
    assert(mock_capture.handle == 0 &&
           mock_capture.last_reason == (REP4_AUDIO_IN_END_SERVICE | REP_AUDIO_IN_END_SUSPENDED));
    input_action = INPUT_ACT_OPEN;
    control_step(ROUNDIE_ELF_RESUME);
    power_drive();
    assert(input_event_count == events + 1 && input_events[events].status == REP_ERR_UNAVAILABLE);
    assert(input_events[events].handle == abi4_data.input_sessions[2]);
    assert(input_end_payload(events).reason == REP_AUDIO_IN_END_SUSPENDED);
    assert(input_session_count == 4 && mock_capture.handle != 0);

    /* Stop: the capture ends; nothing refers to the application afterwards. */
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    assert(mock_capture.handle == 0 && mock_capture.client == NULL);
    assert(mock_capture.last_reason == (REP4_AUDIO_IN_END_SERVICE | REP_AUDIO_IN_END_STOPPED) ||
           mock_capture.last_reason == ROUNDIE_AUDIO_END_CLOSED);
    assert(roundie_elf_sub_count(REP_SVC_AUDIO_IN, REP_AUDIO_IN_TOPIC_LEVEL) == 0);
    free(declared);
    puts("ABI4 audio_in: permission, arguments, busy, read, state, level events, failure, close, suspend, "
         "stop PASS; host only");
}

static void abi4_storage_tests(void)
{
    char root[] = "/tmp/roundie-storage4-XXXXXX";
    assert(mkdtemp(root) != NULL);
    char directory[128];
    snprintf(directory, sizeof(directory), "%s/app-data/basic", root);
    char contents[REP_STORAGE_IO_MAX];
    assert(!roundie_elf_service_add(REP_SVC_STORAGE, 0, 0, &abi4_test_table, &abi4_test_ops)); /* built in */
    /* The fixture declares USE(TIME 1.0); this copy declares USE(STORAGE 1.0). */
    unsigned char *declared = malloc(fixture_size);
    assert(declared != NULL);
    memcpy(declared, fixture, fixture_size);
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(declared, fixture_size, &info, error));
    size_t offset = info.manifest_offset + sizeof(rep4_manifest_header_t) + sizeof(rep4_service_decl_t);
    rep4_service_decl_t declaration;
    memcpy(&declaration, declared + offset, sizeof(declaration));
    assert(declaration.service == REP_SVC_TIME && declaration.flags == 0);
    declaration.service = REP_SVC_STORAGE;
    memcpy(declared + offset, &declaration, sizeof(declaration));

    /* Undeclared: the table is refused. */
    storage_reset(STORAGE_UNDECLARED);
    abi4_load(6, fixture, fixture_size);
    uint32_t generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING && abi4_calls[1] == 1);
    assert(storage_unload(generation) == 0);

    /* Argument checks, the longest name, write and read back through the
     * callback stack, absent files; parent directories are created. */
    storage_reset(STORAGE_BASIC);
    roundie_elf_storage4_bind(directory);
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    storage_drive();
    assert(storage_count == 6 && storage_completed == 6);
    assert(storage_status[0] == REP_OK && storage_status[1] == REP_OK);    /* 31-byte name */
    assert(storage_status[2] == REP_OK && storage_done[2].bytes == 5 && storage_done[2].file_size == 5);
    assert(storage_status[3] == REP_OK && storage_done[3].bytes == 4 && storage_done[3].file_size == 5);
    assert(storage_back_length == 4 && memcmp(storage_back, "ello", 4) == 0);
    assert(storage_status[4] == REP_ERR_UNAVAILABLE && storage_done[4].bytes == 0);
    assert(storage_status[5] == REP_ERR_UNAVAILABLE);
    assert(storage_file(directory, "a.txt", contents, sizeof(contents)) == 5 && memcmp(contents, "hello", 5) == 0);
    assert(storage_entries(directory) == 1); /* no temporary file left */
    assert(storage_unload(generation) == 0);

    /* Copy-in, cancellation before the worker started, FIFO order. */
    storage_reset(STORAGE_CANCEL);
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    storage_drive();
    assert(storage_completed == 3);
    assert(storage_status[0] == REP_OK && storage_status[1] == REP_ERR_CANCELLED && storage_status[2] == REP_OK);
    assert(storage_back_length == 5 && memcmp(storage_back, "hello", 5) == 0);
    assert(storage_file(directory, "a.txt", contents, sizeof(contents)) == 5 && memcmp(contents, "hello", 5) == 0);
    assert(storage_unload(generation) == 0); /* the last read's result is released at stop */

    /* Quotas (built with 4 files and 10000 bytes): refused writes change nothing. */
    snprintf(directory, sizeof(directory), "%s/app-data/files", root);
    roundie_elf_storage4_bind(directory);
    storage_reset(STORAGE_FILES);
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    storage_drive();
    assert(storage_count == CONFIG_ROUNDIE_REP4_STORAGE_FILES + 1U && storage_completed == storage_count);
    for (uint32_t i = 0; i < CONFIG_ROUNDIE_REP4_STORAGE_FILES; i++) {
        assert(storage_status[i] == REP_OK);
    }
    assert(storage_status[CONFIG_ROUNDIE_REP4_STORAGE_FILES] == REP_ERR_LIMIT);
    assert(storage_entries(directory) == CONFIG_ROUNDIE_REP4_STORAGE_FILES);
    assert(storage_unload(generation) == 0);
    snprintf(directory, sizeof(directory), "%s/app-data/bytes", root);
    roundie_elf_storage4_bind(directory);
    storage_reset(STORAGE_BYTES);
    memset(abi4_data.storage_data, 0x5a, sizeof(abi4_data.storage_data));
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    memset(abi4_data.storage_data, 0x5a, sizeof(abi4_data.storage_data)); /* abi4_load cleared it */
    storage_drive();
    assert(storage_completed == 5);
    assert(storage_status[0] == REP_OK && storage_status[1] == REP_OK);
    assert(storage_status[2] == REP_ERR_LIMIT && storage_status[3] == REP_OK && storage_status[4] == REP_OK);
    assert(storage_file(directory, "f2", contents, sizeof(contents)) ==
           (long)(CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES - 2U * REP_STORAGE_IO_MAX));
    assert(storage_file(directory, "f1", contents, sizeof(contents)) == REP_STORAGE_IO_MAX);
    assert(storage_unload(generation) == 0);

#ifdef TEST_ELF_WRAP_IO
    /* A read's completion, once published, finds its result ready: the
     * executor delivers it, copies the data out and closes the handle while
     * the worker has not yet returned from op_finish. A job published before
     * it was DONE answered INVALID here and leaked its slot (the STOP test
     * below then finds the queue short). */
    snprintf(directory, sizeof(directory), "%s/app-data/publish", root);
    roundie_elf_storage4_bind(directory);
    storage_reset(STORAGE_PUBLISH);
    storage_publish_calls = 0;
    atomic_store(&storage_publish_hold, 1);
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    pthread_t publisher;
    assert(pthread_create(&publisher, NULL, storage_poll_twice, NULL) == 0);
    while (atomic_load(&storage_publish_hold) != 2) {
        sched_yield();
    }
    for (unsigned i = 0; i < 8 && storage_completed < 2; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    assert(storage_completed == 2 && storage_status[1] == REP_OK);
    assert(storage_back_length == 5 && memcmp(storage_back, "hello", 5) == 0);
    atomic_store(&storage_publish_hold, 3);
    assert(pthread_join(publisher, NULL) == 0);
    atomic_store(&storage_publish_hold, 0);
    assert(storage_unload(generation) == 0);
#endif

    /* STOP with the queue full (section 8.3): the writes accepted before STOP
     * still run, the one cancelled before stays cancelled, the read is skipped;
     * nothing is delivered, every slot and copy is freed (LeakSanitizer checks
     * the copies at exit). */
    snprintf(directory, sizeof(directory), "%s/app-data/stop", root);
    roundie_elf_storage4_bind(directory);
    storage_reset(STORAGE_STOP);
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    assert(storage_count == ROUNDIE_ELF_STORAGE4_JOBS);
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    assert(roundie_elf_storage4_pending() == ROUNDIE_ELF_STORAGE4_JOBS && storage_entries(directory) == 0);
    unsigned drained = 0;
    while (roundie_elf_storage4_poll()) {
        drained++;
    }
    assert(drained == ROUNDIE_ELF_STORAGE4_JOBS && roundie_elf_storage4_pending() == 0);
    assert(storage_file(directory, "q0", contents, sizeof(contents)) == 64);
    assert(storage_file(directory, "q1", contents, sizeof(contents)) == -1);
    assert(storage_file(directory, "q3", contents, sizeof(contents)) == 64);
    assert(storage_entries(directory) == 2 && storage_completed == 0 && rep4_core_op_count(&core4) == 0);

    /* Saving at stop: on_stop and on_destroy submit without handles; the
     * jobs run after unload from their own copies. A relaunch queues behind
     * them (FIFO across instances) and reads the saved state. */
    snprintf(directory, sizeof(directory), "%s/app-data/save", root);
    roundie_elf_storage4_bind(directory);
    storage_reset(STORAGE_SAVE);
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    control_step(ROUNDIE_ELF_UNLOAD);
    abi4_unloaded(generation);
    assert(status.detached_submitted == 3 && roundie_elf_storage4_pending() == 4);
    assert(storage_entries(directory) == 0 && storage_completed == 0);
    assert(roundie_elf_storage4_poll() && storage_file(directory, "s0", contents, sizeof(contents)) == 5);
    storage_reset(STORAGE_RELAUNCH);
    abi4_load(6, declared, fixture_size); /* while three detached jobs still wait */
    generation = status.instance;
    assert(storage_count == 1 && roundie_elf_storage4_pending() == 4);
    storage_drive();
    assert(storage_completed == 1 && storage_status[0] == REP_OK);
    assert(storage_back_length == 5 && memcmp(storage_back, "saved", 5) == 0);
    assert(storage_file(directory, "s0", contents, sizeof(contents)) == -1);    /* written, then removed */
    assert(storage_file(directory, "last", contents, sizeof(contents)) == 3);
    assert(storage_entries(directory) == 2);
    assert(storage_unload(generation) == 0 && roundie_elf_storage4_pending() == 0);

#ifdef TEST_ELF_WRAP_IO
    /* A cancel that reaches a RUNNING write before it changed anything wins. */
    snprintf(directory, sizeof(directory), "%s/app-data/running", root);
    roundie_elf_storage4_bind(directory);
    storage_reset(STORAGE_RUNNING);
    storage_cancelled_running = false;
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    atomic_store(&storage_hold, 1);
    pthread_t holder;
    assert(pthread_create(&holder, NULL, storage_poll_once, NULL) == 0);
    while (atomic_load(&storage_hold) != 2) {
        sched_yield();
    }
    mock_clock += 2000000;
    for (unsigned i = 0; i < 4 && !storage_cancelled_running; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    assert(storage_cancelled_running && storage_completed == 0);
    atomic_store(&storage_hold, 3);
    assert(pthread_join(holder, NULL) == 0);
    storage_drive();
    assert(storage_completed == 1 && storage_status[0] == REP_ERR_CANCELLED);
    assert(storage_entries(directory) == 0); /* neither c0 nor its temporary */
    assert(storage_unload(generation) == 0);
    atomic_store(&storage_hold, 0);
#endif

    /* No private storage bound: refused at the call. */
    roundie_elf_storage4_bind(NULL);
    storage_reset(STORAGE_UNBOUND);
    abi4_load(6, declared, fixture_size);
    generation = status.instance;
    assert(storage_unload(generation) == 0);

    /* io_worker on its own thread, racing completion, delivery and stop. */
    snprintf(directory, sizeof(directory), "%s/app-data/race", root);
    roundie_elf_storage4_bind(directory);
    storage_worker_t worker = {false, 0};
    pthread_t thread;
    assert(pthread_create(&thread, NULL, storage_worker, &worker) == 0);
    unsigned seed = 12345U;
    for (unsigned run = 0; run < 200; run++) {
        storage_reset(STORAGE_RACE);
        abi4_load(6, declared, fixture_size);
        generation = status.instance;
        seed = seed * 1103515245U + 12345U;
        unsigned steps = (seed >> 16) % 6U;
        for (unsigned i = 0; i < steps; i++) {
            sched_yield();
            roundie_elf_step(esp_timer_get_time());
        }
        control_step(ROUNDIE_ELF_UNLOAD);
        abi4_unloaded(generation);
        for (uint32_t i = 0; i < storage_count; i++) {
            assert(storage_status[i] == 1 || storage_status[i] == REP_OK); /* delivered at most once */
        }
    }
    atomic_store(&worker.stop, true);
    assert(pthread_join(thread, NULL) == 0);
    /* The last instance's detached jobs: run or skipped, and freed. */
    drained = 0;
    while (roundie_elf_storage4_poll()) {
        drained++;
    }
    assert(drained <= ROUNDIE_ELF_STORAGE4_JOBS);
    roundie_elf_storage4_bind(NULL);
    char command[160];
    free(declared);
    snprintf(command, sizeof(command), "rm -rf '%s'", root);
    assert(system(command) == 0);
    printf("ABI4 storage: argument checks, copy-in, cancel queued and running, quotas, stop with queued jobs, 200 stop races "
           "(%u jobs on a worker thread) PASS; host only\n", worker.ran);
}

static void abi4_runtime_tests(const char *path)
{
    FILE *source = fopen(path, "rb");
    assert(source != NULL);
    fixture_size = fread(fixture, 1, sizeof(fixture), source);
    assert(fclose(source) == 0);
    roundie_elf_set_firmware_version("test-4.0");
    mock_step = 1000;

    /* Lifecycle with core calls, timers, suspend/resume and ordered stop. */
    const void *driver_local = NULL;
    abi4_foreign = &driver_local;
    while (roundie_elf_log_poll()) {
        /* earlier lines */
    }
    unsigned lines_before = app_lines;
    abi4_load(0, fixture, fixture_size);
    assert(driver_local == NULL);
    uint32_t generation = status.instance;
    /* The worker writes the queued lines, the copies outliving the callback. */
    assert(app_lines == lines_before);
    assert(!roundie_elf_log_poll());
    char expected_line[64];
    snprintf(expected_line, sizeof(expected_line), "instance=%u abcd", (unsigned)generation);
    assert(app_lines == lines_before + 2U && strcmp(app_line, expected_line) == 0);
    assert(status.abi_version == REP4_ABI && status.state == ROUNDIE_ELF_RUNNING && status.error[0] == '\0');
    assert(abi4_calls[0] == 1 && abi4_calls[1] == 1 && abi4_calls[2] == 0);
    assert(roundie_elf_post(generation, 1) == ESP_ERR_INVALID_STATE); /* no ABI 2 mailbox */
    uint32_t timers_before = status.timers_delivered;
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_calls[2] == 0);
    mock_clock += 250000; /* the periodic timer is one period late */
    for (unsigned i = 0; i < 3; i++) {
        roundie_elf_step(esp_timer_get_time());
    }
    assert(abi4_data.event_count == 2 && status.timers_delivered - timers_before == 2);
    assert(abi4_expirations(abi4_find(abi4_data.timers[0])) == 2); /* counted, not replayed */
    assert(abi4_expirations(abi4_find(abi4_data.timers[1])) == 1);
    assert((abi4_find(abi4_data.timers[1])->flags & REP_EVENT_F_GAP) == 0);

    control_step(ROUNDIE_ELF_SUSPEND);
    assert(status.state == ROUNDIE_ELF_SUSPENDED && abi4_calls[3] == 1 && abi4_data.timers[4] != 0);
    unsigned callbacks_before = status.callbacks;
    mock_clock += 1000000;
    roundie_elf_step(esp_timer_get_time());
    assert(status.callbacks == callbacks_before && core4.phase == REP4_PHASE_SUSPENDED);
    control_step(ROUNDIE_ELF_RESUME);
    assert(status.state == ROUNDIE_ELF_RUNNING && abi4_calls[4] == 1 && abi4_data.timers[5] != 0);
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_data.event_count == 3);
    assert(abi4_data.events[2].handle == abi4_data.timers[4]);
    assert((abi4_data.events[2].flags & REP_EVENT_F_GAP) != 0);
    assert(abi4_expirations(&abi4_data.events[2]) == 1);
    /* The periodic timer restarted its phase: no burst for the suspended second. */
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_data.event_count == 3);
    mock_clock += 100000;
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_data.event_count == 4 && abi4_data.events[3].handle == abi4_data.timers[0]);
    assert(abi4_expirations(&abi4_data.events[3]) == 1);

    roundie_elf_status_t before;
    roundie_elf_status(&before);
    control_step(ROUNDIE_ELF_STOP);
    assert(status.state == ROUNDIE_ELF_STOPPED && abi4_calls[5] == 1 && status.error[0] == '\0');
    roundie_elf_status_t after;
    roundie_elf_status(&after);
    /* Periodic, fired one-shot, GAP one-shot and resume one-shot: all closed by the system. */
    assert(after.resources_reclaimed - before.resources_reclaimed == 4);
    control_step(ROUNDIE_ELF_STOP); /* idempotent */
    assert(abi4_calls[5] == 1 && abi4_calls[6] == 0);
    abi4_previous[0] = abi4_data.timers[0];
    abi4_previous[1] = abi4_data.timers[1];
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(abi4_calls[6] == 1);
    abi4_unloaded(generation); /* the unreleased 64-byte allocation was reclaimed */

    /* The next instance: previous handles are stale; an event failure unloads. */
    abi4_load(3, fixture, fixture_size);
    generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING && abi4_calls[0] == 1 && abi4_calls[1] == 1);
    assert(abi4_data.timers[0] != abi4_previous[0] && abi4_data.timers[0] != abi4_previous[1]);
    mock_clock += 60000;
    roundie_elf_step(esp_timer_get_time());
    assert(abi4_calls[2] == 1 && strcmp(status.error, "callback-event") == 0);
    assert(abi4_calls[5] == 1 && abi4_calls[6] == 1);
    abi4_unloaded(generation);

    /* init fails: no start or stop, destroy still runs, nothing leaks. */
    abi4_load(1, fixture, fixture_size);
    generation = status.instance;
    assert(strcmp(status.error, "callback-init") == 0);
    assert(abi4_calls[0] == 1 && abi4_calls[1] == 0 && abi4_calls[5] == 0 && abi4_calls[6] == 1);
    abi4_unloaded(generation);

    /* Wrong descriptor size: no application callback at all. */
    abi4_load(2, fixture, fixture_size);
    generation = status.instance;
    assert(strcmp(status.error, "application-descriptor") == 0);
    for (unsigned i = 0; i < 7; i++) {
        assert(abi4_calls[i] == 0);
    }
    abi4_unloaded(generation);

    /* Section 4.3 input rule: a later, larger descriptor whose appended
     * members are zero is accepted (init runs and fails in mode 1); a
     * non-zero appended member, one beyond the image or an unaligned size is
     * refused before any callback. */
    abi4_descriptor_tail = sizeof(abi4_image.tail);
    abi4_load(1, fixture, fixture_size);
    generation = status.instance;
    assert(strcmp(status.error, "callback-init") == 0 && abi4_calls[0] == 1);
    abi4_unloaded(generation);
    const uint32_t refused_tails[] = {sizeof(abi4_image.tail), sizeof(abi4_image.tail) + 4U, 2U};
    for (unsigned i = 0; i < 3; i++) {
        abi4_descriptor_tail = refused_tails[i];
        abi4_image.tail[1] = i == 0 ? 1U : 0U;
        abi4_load(1, fixture, fixture_size);
        generation = status.instance;
        assert(strcmp(status.error, "application-descriptor") == 0 && abi4_calls[0] == 0);
        abi4_unloaded(generation);
    }
    abi4_image.tail[1] = 0;
    abi4_descriptor_tail = 0;

    /* Optional callbacks (device-services 8.3, D7): init, suspend, resume,
     * stop and destroy may be NULL; the instance still runs, suspends,
     * resumes and unloads with nothing left. A NULL start or on_event, or an
     * optional callback outside the image, is refused before any call. */
    rep_descriptor_v4_t full = abi4_image.descriptor;
    abi4_image.descriptor.init = NULL;
    abi4_image.descriptor.suspend = NULL;
    abi4_image.descriptor.resume = NULL;
    abi4_image.descriptor.stop = NULL;
    abi4_image.descriptor.destroy = NULL;
    abi4_hook_count = 0;
    abi4_load(12, fixture, fixture_size);
    generation = status.instance;
    assert(status.state == ROUNDIE_ELF_RUNNING && abi4_calls[0] == 0 && abi4_calls[1] == 1);
    assert(abi4_hook_count == 0);
    control_step(ROUNDIE_ELF_SUSPEND);
    assert(status.state == ROUNDIE_ELF_SUSPENDED && abi4_calls[3] == 0);
    control_step(ROUNDIE_ELF_RESUME);
    assert(status.state == ROUNDIE_ELF_RUNNING && abi4_calls[4] == 0);
    control_step(ROUNDIE_ELF_UNLOAD);
    assert(abi4_calls[5] == 0 && abi4_calls[6] == 0 && status.app_result == 0);
    abi4_unloaded(generation);
    /* Service hooks (D1): every hook once per transition, in the order the
     * services were added, also when the application has no callback. */
    static const uint32_t hook_order[] = {
        ABI4_TEST_SERVICE << 8 | 2U, ABI4_HOOK_SERVICE << 8 | 2U, ABI4_TEST_SERVICE << 8 | 3U,
        ABI4_HOOK_SERVICE << 8 | 3U, ABI4_TEST_SERVICE << 8 | 1U, ABI4_HOOK_SERVICE << 8 | 1U,
    };
    assert(abi4_hook_count == 6 && memcmp(abi4_hooks, hook_order, sizeof(hook_order)) == 0);
    abi4_image.descriptor = full;
    static const unsigned char outside[4] = {0};
    for (unsigned i = 0; i < 4; i++) {
        if (i == 0) {
            abi4_image.descriptor.start = NULL;
        } else if (i == 1) {
            abi4_image.descriptor.on_event = NULL;
        } else if (i == 2) {
            memcpy(&abi4_image.descriptor.destroy, &(const void *){outside}, sizeof(void *));
        } else {
            memcpy(&abi4_image.descriptor.suspend, &(const void *){outside}, sizeof(void *));
        }
        abi4_load(12, fixture, fixture_size);
        generation = status.instance;
        assert(strncmp(status.error, "application-", 12) == 0);
        for (unsigned call = 0; call < 7; call++) {
            assert(abi4_calls[call] == 0);
        }
        abi4_unloaded(generation);
        abi4_image.descriptor = full;
    }

    /* Launch check: the optional TIME declaration made REQUIRED fails before
     * relocation, since the firmware implements no time service yet. */
    unsigned char *patched = malloc(fixture_size);
    assert(patched != NULL);
    memcpy(patched, fixture, fixture_size);
    roundie_elf_info_t info;
    char error[ROUNDIE_ELF_ERROR_SIZE];
    assert(roundie_elf_validate(patched, fixture_size, &info, error));
    size_t declaration = info.manifest_offset + sizeof(rep4_manifest_header_t) + sizeof(rep4_service_decl_t);
    rep4_service_decl_t time;
    memcpy(&time, patched + declaration, sizeof(time));
    assert(time.service == REP_SVC_TIME && time.flags == 0);
    time.flags = REP4_DECL_REQUIRED;
    memcpy(patched + declaration, &time, sizeof(time));
    unsigned loads = load_count;
    abi4_load(0, patched, fixture_size);
    generation = status.instance;
    assert(strcmp(status.error, "manifest-unsupported:0x0a") == 0 && load_count == loads);
    for (unsigned i = 0; i < 7; i++) {
        assert(abi4_calls[i] == 0);
    }
    abi4_unloaded(generation);
    free(patched);
    abi4_operation_tests();
    abi4_storage_tests();
    abi4_power_tests();
    puts("ABI4 core v1 lifecycle/timers/suspend/stop order/stale handles/launch check PASS; host only");
}

int main(int argc, char **argv)
{
    assert(argc == 3 || argc == 4);
    FILE *source = fopen(argv[1], "rb");
    assert(source != NULL);
    fixture_size = fread(fixture, 1, sizeof(fixture), source);
    assert(fclose(source) == 0);
    validation_tests();
    relro_region_tests();
    roundie_elf_power4_configure(POWER_TEST_FEATURES);
    roundie_elf_power4_configure(REP_POWER_F_BATTERY); /* once only */
    const roundie_elf_display_config_t display = {360, 360, true, false, true};
    roundie_elf_display4_configure(&display);
    const roundie_elf_motion_config_t motion = {REP_MOTION_SENSOR_ACCEL | REP_MOTION_SENSOR_GYRO, 20000, 1000000,
                                                8000, 512, motion_demand_changed};
    roundie_elf_motion4_configure(&motion);
    roundie_elf_motion4_configure(&motion); /* once only */
    roundie_elf_audio4_configure();
    roundie_elf_audio_in4_configure();
    assert(roundie_elf_service_add(ABI4_TEST_SERVICE, 0, 0, &abi4_test_table, &abi4_test_ops));
    assert(roundie_elf_service_add(ABI4_HOOK_SERVICE, 0, 0, &abi4_second_table, &abi4_second_ops));
    roundie_elf_set_worker_wake(count_worker_wake);
    assert(!roundie_elf_prepare()); /* Default denied: Safe Mode/pending boot. */
    roundie_elf_set_allowed(true);
    roundie_elf_bind_executor((void *)1);
    for (mode = 0; mode <= 7; mode++) {
        roundie_elf_set_allowed(true);
        assert(roundie_elf_prepare());
        assert(!roundie_elf_prepare());
        current_task = (void *)2;
        assert(!roundie_elf_execute(fixture, fixture_size));
        current_task = (void *)1;
        fail_alloc = mode == 1;
        assert(roundie_elf_execute(fixture, fixture_size));
        fail_alloc = false;
        assert(!roundie_elf_busy() && allocations_live == 0 && live_bytes == 0);
        assert(!roundie_elf_execute(fixture, fixture_size)); /* double execution/unload */
        roundie_elf_status_t result;
        roundie_elf_status(&result);
        assert(result.alloc_bytes == 0);
        if (mode == 0 || mode == 6) {
            assert(result.executed && result.app_result == (mode == 6 ? -7 : 42));
            assert(result.alloc_peak == 128 && result.error[0] == 0);
            assert(result.before.internal_free == result.after.internal_free);
        } else {
            assert(!result.executed && result.error[0] != 0);
        }
    }
    mode = 0;
    roundie_elf_set_allowed(true);
    for (unsigned i = 0; i < 5; i++) {
        assert(roundie_elf_prepare());
        assert(roundie_elf_execute(fixture, fixture_size));
        assert(live_bytes == 0 && allocations_live == 0);
    }
    assert(rep_abi_v1(1) == NULL && app_api->release(previous_instance, (void *)1) == -1);
    assert(roundie_elf_prepare());
    assert(roundie_elf_execute(NULL, 0));
    assert(!roundie_elf_busy());
    fail_queue = true;
    assert(roundie_elf_submit(fixture, fixture_size) == ESP_ERR_NO_MEM);
    fail_queue = false;
    fail_task = true;
    assert(roundie_elf_submit(fixture, fixture_size) == ESP_ERR_NO_MEM);
    fail_task = false;
    fail_send = true;
    assert(roundie_elf_submit(fixture, fixture_size) == ESP_ERR_INVALID_STATE);
    fail_send = false;
    /* M9.1: an executor whose stack guard did not arm refuses every load. */
    atomic_store(&guard_state, GUARD_FAILED);
    assert(roundie_elf_submit(fixture, fixture_size) == ESP_ERR_NOT_SUPPORTED);
    assert(!roundie_elf_busy() && !roundie_elf_input_busy());
    atomic_store(&guard_state, GUARD_PENDING);
    executor_once(false);
    executor_once(true);
    wait_tests();
    {
        /* Without a sleep there is no recheck. */
        unsigned before = rechecks;
        executor_once(false);
        assert(rechecks == before);
    }
    executor_after_sleep(false);
    executor_after_sleep(true);
    roundie_elf_set_allowed(false);
    assert(roundie_elf_submit(fixture, fixture_size) == ESP_ERR_INVALID_STATE);
    assert(!roundie_elf_busy() && allocations_live == 0);
    runtime_tests(argv[2]);
    if (argc == 4) {
        abi4_runtime_tests(argv[3]);
    }
    printf("ELF production validation/lifecycle PASS; loads=%u deinit=%u callbacks=%u\n",
           load_count, deinit_count, callback_count);
    return 0;
}
