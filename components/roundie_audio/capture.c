/* Microphone capture (docs/device-services.md 12.8): one session at a time.
 * A task that exists only while a session does opens the board's input codec at the session's rate, reads
 * CHUNK_FRAMES stereo frames at a time and stores them, converted to the
 * session's layout, in a ring the owner reads from.
 *
 * The ring has one producer (the capture task) and one consumer (read()).
 * The consumer reads under `mutex`, and the task frees the ring only under
 * it, so a read never touches freed storage. The task writes without the
 * lock and only whole chunks: a chunk that does not fit is dropped. */
#include <stdatomic.h>
#include <string.h>
#include "audio_private.h"
#include "esp_attr.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "roundie_board.h"
#include "roundie_stream.h"

#define CHUNK_FRAMES ROUNDIE_AUDIO_CHUNK_FRAMES
#define TASK_STACK 3072
#define TASK_PRIORITY 4 /* as the speaker's task */
/* While the codec opens: below the Application Executor (priority 2, core 1).
 * Measured on the 1.85B (0.3.162/0.3.163-probe): esp_codec_dev_open takes
 * 68-89 ms; at TASK_PRIORITY the task, woken by open() from an application
 * callback, held core 1 for 39-56 ms of it, so the callback took ~50 ms; at
 * this priority the wake returns in 52-61 us. Which part of the open keeps
 * the CPU is not established. */
#define OPEN_PRIORITY 1
#define MUTEX_WAIT_MS 50
#define POLL_TICKS ((TickType_t)1)
#define WARMUP_MS ROUNDIE_AUDIO_CAPTURE_WARMUP_MS
#define WARMUP_MIN_FRAMES ROUNDIE_AUDIO_CAPTURE_WARMUP_MIN_FRAMES

static const char *TAG = "capture";

typedef struct {
    bool open; /* from open() until the task released the session */
    bool closing;
    uint32_t end_reason; /* given to the client instead of the task's own, when set */
    uint32_t generation;
    uint32_t revocations; /* at open */
    uint32_t owner;
    uint32_t sample_rate;
    uint8_t channels;
    uint8_t *storage;
    roundie_ring_t ring;
    const roundie_audio_capture_client_t *client;
    uint32_t context;
    roundie_audio_capture_info_t info; /* overruns, frames, peak, running */
} session_t;

static esp_codec_dev_handle_t microphone;
static SemaphoreHandle_t mutex;
static roundie_board_t *microphone_board;
static bool task_running; /* under mutex */
static session_t session;
static atomic_bool capture_allowed = true; /* the user's microphone switch */
static atomic_bool capture_running;        /* a session holds the hardware path */
/* Session to end, set before the mutex is tried: a caller that times out on it
 * still stops the recording (F13). */
static _Atomic uint32_t end_request;
static _Atomic uint32_t end_request_reason;
/* Counts switch-offs: a session opened before one ends, however soon the
 * switch is on again. */
static _Atomic uint32_t revocations;
static void (*_Atomic capture_changed)(void);

/* The state is stored under mutex, so it follows the sessions' order; the hook
 * runs after it is released. */
static void report_running(void)
{
    void (*changed)(void) = atomic_load(&capture_changed);
    if (changed != NULL) {
        changed();
    }
}
static uint32_t generation_counter;
static bool codec_open; /* capture task only */
static uint32_t warmup_frames; /* capture task only: frames still to drop */

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool ready;
    const char *step;
    bool ack;
    uint8_t id[2];
    uint8_t microphones;
    uint32_t captures;
    uint32_t overruns;
    uint32_t errors;
} state = {.step = "not started"};

static void count_error(void)
{
    portENTER_CRITICAL(&state_lock);
    state.errors++;
    portEXIT_CRITICAL(&state_lock);
}

/* Capture task only. Closes the codec, frees the ring, clears the session,
 * then tells the client why it ended (an end_reason set by end() wins). */
static void release(uint32_t reason)
{
    if (codec_open) {
        esp_codec_dev_close(microphone);
        codec_open = false;
    }
    roundie_audio_rate_release(true);
    xSemaphoreTake(mutex, portMAX_DELAY);
    const roundie_audio_capture_client_t *client = session.client;
    uint32_t context = session.context;
    uint32_t overruns = session.info.overruns;
    uint32_t frames = session.info.frames;
    if (session.end_reason != 0) {
        reason = session.end_reason;
    }
    heap_caps_free(session.storage);
    session.storage = NULL;
    session.closing = true; /* read() refuses the freed ring */
    xSemaphoreGive(mutex);
    /* Before the session is cleared: no new open may run alongside. */
    (void)roundie_board_microphone_dma(microphone_board, false);
    xSemaphoreTake(mutex, portMAX_DELAY);
    memset(&session, 0, sizeof(session));
    atomic_store(&capture_running, false);
    xSemaphoreGive(mutex);
    report_running();
    portENTER_CRITICAL(&state_lock);
    state.captures++;
    state.overruns += overruns;
    portEXIT_CRITICAL(&state_lock);
    if (client != NULL) {
        client->ended(context, reason, overruns, frames);
    }
}

static void capture_task(void *unused)
{
    (void)unused;
    EXT_RAM_BSS_ATTR static int16_t stereo[2U * CHUNK_FRAMES];
    EXT_RAM_BSS_ATTR static int16_t pcm[2U * CHUNK_FRAMES];
    for (;;) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        bool open = session.open;
        bool closing = session.closing;
        const roundie_audio_capture_client_t *client = session.client;
        uint32_t context = session.context;
        uint32_t sample_rate = session.sample_rate;
        uint8_t channels = session.channels;
        uint32_t generation = session.generation;
        bool revoked = session.revocations != atomic_load(&revocations);
        if (!open) {
            task_running = false;
        } else if (!session.closing && atomic_load(&end_request) == generation) {
            session.closing = closing = true;
            session.end_reason = atomic_load(&end_request_reason);
        }
        xSemaphoreGive(mutex);
        if (!open) {
            vTaskDelete(NULL);
        }
        /* The user's switch, read before every chunk: off stops the recording
         * even if set_allowed() could not take the mutex (F13). */
        if (!closing && (revoked || !atomic_load(&capture_allowed) || (client != NULL && !client->alive(context)))) {
            closing = true;
        }
        if (closing) {
            release(ROUNDIE_AUDIO_END_CLOSED);
            continue;
        }
        if (!codec_open) {
            /* The codec always runs 16-bit stereo, as the speaker does: the
             * shared clocks need the same frame on both directions. */
            esp_codec_dev_sample_info_t format = {
                .bits_per_sample = 16,
                .channel = 2,
                .sample_rate = sample_rate,
            };
            vTaskPrioritySet(NULL, OPEN_PRIORITY);
            int opened = esp_codec_dev_open(microphone, &format);
            vTaskPrioritySet(NULL, TASK_PRIORITY);
            if (opened != ESP_CODEC_DEV_OK) {
                /* esp_codec_dev 1.6.2 leaves a failed open half open (audio.c). */
                ESP_LOGE(TAG, "codec open failed (%d)", opened);
                esp_codec_dev_close(microphone);
                count_error();
                release(ROUNDIE_AUDIO_END_FAILED);
                continue;
            }
            codec_open = true;
            warmup_frames = sample_rate * WARMUP_MS / 1000U;
            if (warmup_frames < WARMUP_MIN_FRAMES) {
                warmup_frames = WARMUP_MIN_FRAMES;
            }
        }
        /* Blocks for one chunk (16 ms at 16 kHz); bounded by the driver's
         * 1 s timeout if the clocks stopped. */
        int read = esp_codec_dev_read(microphone, stereo, (int)sizeof(stereo));
        if (read != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "codec read failed (%d)", read);
            count_error();
            release(ROUNDIE_AUDIO_END_FAILED);
            continue;
        }
        if (warmup_frames > 0) {
            warmup_frames = warmup_frames > CHUNK_FRAMES ? warmup_frames - CHUNK_FRAMES : 0;
            continue;
        }
        if (!atomic_load(&capture_allowed)) {
            continue; /* switched off during the read: the chunk is dropped */
        }
        roundie_pcm_from_stereo(stereo, CHUNK_FRAMES, channels, pcm);
        size_t bytes = (size_t)CHUNK_FRAMES * channels * sizeof(int16_t);
        uint16_t peak[2];
        roundie_pcm_peak(pcm, CHUNK_FRAMES, channels, peak);
        /* The storage stays until this task frees it; only read() competes,
         * and it only makes room. */
        bool stored = roundie_ring_free(&session.ring) >= bytes;
        if (stored) {
            (void)roundie_ring_write(&session.ring, pcm, bytes);
        }
        xSemaphoreTake(mutex, portMAX_DELAY);
        session.info.frames += CHUNK_FRAMES;
        if (!stored) {
            session.info.overruns++;
        }
        session.info.peak[0] = peak[0];
        session.info.peak[1] = peak[1];
        session.info.running = true;
        roundie_audio_capture_info_t info = session.info;
        info.buffered = (uint32_t)roundie_ring_used(&session.ring);
        info.closing = session.closing;
        xSemaphoreGive(mutex);
        if (client != NULL) {
            client->chunk(context, &info);
        }
    }
}

void roundie_audio_capture_start(roundie_board_t *board)
{
    roundie_board_microphone_t board_microphone;
    esp_err_t error = roundie_board_microphone_start(board, &board_microphone);
    portENTER_CRITICAL(&state_lock);
    state.step = board_microphone.failed_step;
    state.ack = board_microphone.codec_ack;
    memcpy(state.id, board_microphone.codec_id, sizeof(state.id));
    state.microphones = board_microphone.microphones;
    portEXIT_CRITICAL(&state_lock);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "No microphone input: %s (%s)", board_microphone.failed_step, esp_err_to_name(error));
        return;
    }
    mutex = xSemaphoreCreateMutex();
    if (mutex == NULL) {
        portENTER_CRITICAL(&state_lock);
        state.step = "capture mutex";
        portEXIT_CRITICAL(&state_lock);
        ESP_LOGW(TAG, "No microphone input: capture mutex");
        return;
    }
    microphone_board = board;
    microphone = board_microphone.device;
    portENTER_CRITICAL(&state_lock);
    state.ready = true;
    portEXIT_CRITICAL(&state_lock);
}

esp_err_t roundie_audio_capture_open(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                     const roundie_audio_capture_client_t *client, uint32_t context,
                                     roundie_audio_capture_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = 0;
    if (microphone == NULL || mutex == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!roundie_audio_valid_rate(sample_rate) || channels < 1U || channels > 2U || channels > state.microphones) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t *storage = heap_caps_malloc(ROUNDIE_AUDIO_CAPTURE_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        heap_caps_free(storage);
        return ESP_ERR_INVALID_STATE;
    }
    if (!atomic_load(&capture_allowed)) {
        xSemaphoreGive(mutex);
        heap_caps_free(storage);
        return ESP_ERR_NOT_ALLOWED;
    }
    /* A session that is still being released counts as open: BUSY. */
    if (session.open || !roundie_audio_rate_claim(true, sample_rate)) {
        xSemaphoreGive(mutex);
        heap_caps_free(storage);
        return ESP_ERR_INVALID_STATE;
    }
    memset(&session, 0, sizeof(session));
    session.storage = storage;
    roundie_ring_init(&session.ring, storage, ROUNDIE_AUDIO_CAPTURE_RING_BYTES);
    session.owner = owner;
    session.revocations = atomic_load(&revocations);
    session.sample_rate = sample_rate;
    session.channels = channels;
    session.client = client;
    session.context = context;
    generation_counter++;
    if (generation_counter == 0) {
        generation_counter++;
    }
    session.generation = generation_counter;
    session.open = true;
    /* The receive DMA buffers and the task live only as long as a session. */
    bool ready = roundie_board_microphone_dma(microphone_board, true) == ESP_OK;
    if (ready && !task_running) {
        task_running = xTaskCreate(capture_task, "audio_in", TASK_STACK, NULL, TASK_PRIORITY, NULL) == pdPASS;
        ready = task_running;
    }
    if (!ready) {
        (void)roundie_board_microphone_dma(microphone_board, false);
        memset(&session, 0, sizeof(session));
        roundie_audio_rate_release(true);
        xSemaphoreGive(mutex);
        heap_caps_free(storage);
        return ESP_ERR_NO_MEM;
    }
    *out = session.generation;
    atomic_store(&capture_running, true);
    xSemaphoreGive(mutex);
    report_running(); /* the codec takes longer to open than this */
    return ESP_OK;
}

int32_t roundie_audio_capture_read(roundie_audio_capture_t capture, void *out, uint32_t capacity)
{
    if (capture == 0 || out == NULL || mutex == NULL || xSemaphoreTake(mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return -1;
    }
    if (!session.open || session.generation != capture || session.closing) {
        xSemaphoreGive(mutex);
        return -1;
    }
    size_t frame = (size_t)session.channels * sizeof(int16_t);
    size_t length = roundie_ring_used(&session.ring);
    if (length > capacity) {
        length = capacity;
    }
    length -= length % frame;
    size_t copied = roundie_ring_read(&session.ring, out, length);
    xSemaphoreGive(mutex);
    return (int32_t)copied;
}

bool roundie_audio_capture_info(roundie_audio_capture_t capture, roundie_audio_capture_info_t *out)
{
    if (capture == 0 || out == NULL || mutex == NULL || xSemaphoreTake(mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    bool found = session.open && session.generation == capture;
    if (found) {
        *out = session.info;
        out->buffered = (uint32_t)roundie_ring_used(&session.ring);
        out->closing = session.closing;
    }
    xSemaphoreGive(mutex);
    return found;
}

void roundie_audio_capture_set_allowed(bool allowed)
{
    atomic_store(&capture_allowed, allowed);
    if (!allowed) {
        atomic_fetch_add(&revocations, 1U);
    }
    if (allowed || mutex == NULL) {
        return;
    }
    /* open() checks the flag under this mutex: no session starts after this. */
    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return;
    }
    if (session.open && !session.closing) {
        session.closing = true;
        session.end_reason = ROUNDIE_AUDIO_END_CLOSED;
    }
    xSemaphoreGive(mutex);
}

bool roundie_audio_capture_active(void)
{
    return atomic_load(&capture_running);
}

void roundie_audio_capture_set_hook(void (*changed)(void))
{
    atomic_store(&capture_changed, changed);
}

void roundie_audio_capture_end(roundie_audio_capture_t capture, uint32_t reason)
{
    if (capture == 0 || mutex == NULL) {
        return;
    }
    atomic_store(&end_request_reason, reason);
    atomic_store(&end_request, capture);
    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return; /* the capture task applies the request */
    }
    bool mine = session.open && session.generation == capture && !session.closing;
    if (mine) {
        session.closing = true;
        session.end_reason = reason;
    }
    xSemaphoreGive(mutex);
}

bool roundie_audio_capture_release_owner(uint32_t owner, uint32_t timeout_ms)
{
    if (mutex == NULL) {
        return true; /* no capture: nobody owns a session */
    }
    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    bool mine = session.open && session.owner == owner;
    if (mine && !session.closing) {
        session.closing = true;
        session.end_reason = ROUNDIE_AUDIO_END_CLOSED;
    }
    xSemaphoreGive(mutex);
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (mine) {
        if (xSemaphoreTake(mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) == pdTRUE) {
            bool still = session.open && session.owner == owner;
            xSemaphoreGive(mutex);
            if (!still) {
                return true;
            }
        }
        if (esp_timer_get_time() > deadline) {
            return false;
        }
        vTaskDelay(POLL_TICKS);
    }
    return true;
}

esp_err_t roundie_audio_capture_read_register(uint8_t reg, uint8_t *value)
{
    if (microphone == NULL || value == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    int read = 0;
    if (esp_codec_dev_read_reg(microphone, reg, &read) != ESP_CODEC_DEV_OK) {
        return ESP_FAIL;
    }
    *value = (uint8_t)read;
    return ESP_OK;
}

esp_err_t roundie_audio_capture_write_register(uint8_t reg, uint8_t value)
{
    if (microphone == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return esp_codec_dev_write_reg(microphone, reg, value) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

void roundie_audio_capture_status(roundie_audio_status_t *out)
{
    portENTER_CRITICAL(&state_lock);
    out->capture_ready = state.ready;
    out->capture_step = state.step;
    out->capture_ack = state.ack;
    memcpy(out->capture_id, state.id, sizeof(out->capture_id));
    out->microphones = state.microphones;
    out->captures = state.captures;
    out->capture_overruns = state.overruns;
    out->capture_errors = state.errors;
    portEXIT_CRITICAL(&state_lock);
    out->capture_open = false;
    if (mutex != NULL && xSemaphoreTake(mutex, 0) == pdTRUE) {
        out->capture_open = session.open;
        xSemaphoreGive(mutex);
    }
}
