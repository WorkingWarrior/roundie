#include "roundie_audio.h"
#include "audio_private.h"
#include <stdatomic.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "roundie_board.h"
#include "roundie_stream.h"
#include "roundie_tone.h"

#define CHUNK_FRAMES ROUNDIE_AUDIO_CHUNK_FRAMES
#define TONE_AMPLITUDE 16000 /* half of full scale: headroom for the codec and the amplifier */
#define TASK_STACK 4096
#define TASK_PRIORITY 4
#define TONE_MAX_MS 5000U

static const char *TAG = "audio";

typedef struct {
    uint32_t frequency_hz;
    uint32_t duration_ms;
    uint8_t volume_percent;
    bool melody;
    bool wake; /* only wakes the task: a stream was opened */
    int64_t requested_us;
} tone_request_t;

typedef struct {
    uint16_t frequency_hz;
    uint16_t duration_ms;
} note_t;

/* Pachelbel's Canon in D, the theme only, one voice. Eighth, quarter and half notes at 120 ms,
 * 240 ms and 480 ms; pitches in D major (F#5 740, E5 659, D5 587, C#5 554, B4 494, A4 440,
 * G4 392, F#4 370, E4 330). */
#define HALF 480
#define QUARTER 240
#define EIGHTH 120
static const note_t melody[] = {
    {740, HALF}, {659, HALF}, {587, HALF}, {554, HALF}, {494, HALF}, {440, HALF}, {494, HALF}, {554, HALF},
    {587, HALF}, {554, HALF}, {494, HALF}, {440, HALF}, {392, HALF}, {370, HALF}, {392, HALF}, {330, HALF},
    {740, QUARTER}, {659, QUARTER}, {587, QUARTER}, {554, QUARTER}, {494, QUARTER}, {440, QUARTER},
    {494, QUARTER}, {554, QUARTER}, {587, QUARTER}, {554, QUARTER}, {494, QUARTER}, {440, QUARTER},
    {392, QUARTER}, {370, QUARTER}, {392, QUARTER}, {330, QUARTER},
    {740, EIGHTH}, {659, EIGHTH}, {587, EIGHTH}, {554, EIGHTH}, {494, EIGHTH}, {440, EIGHTH}, {494, EIGHTH},
    {554, EIGHTH}, {587, EIGHTH}, {554, EIGHTH}, {494, EIGHTH}, {440, EIGHTH}, {392, EIGHTH}, {370, EIGHTH},
    {392, EIGHTH}, {330, EIGHTH}, {587, 960},
};
#define NOTE_GAP_FRAMES 320U /* 20 ms of silence between notes */

static esp_codec_dev_handle_t device;
static roundie_board_t *audio_board; /* for the register read; set once by init */
static QueueHandle_t requests;
static roundie_audio_status_t status;
static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
static _Atomic bool busy; /* a tone, the melody or a stream owns the codec */
static _Atomic bool stop_requested;
/* An alarm that could not start at once: the audio task plays it as soon as
 * the codec is free. alarm_request is written by the caller before the flag. */
static _Atomic bool alarm_pending;
static tone_request_t alarm_request;
/* A system sound preempted a session: the release keeps busy for it. Written
 * under stream_mutex. */
static bool handover;
static _Atomic uint8_t master_percent = ROUNDIE_AUDIO_MASTER_DEFAULT;
/* The sample rate each direction holds the I2S clocks at, 0 when closed. */
static portMUX_TYPE rate_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t output_rate;
static uint32_t input_rate;

/* The one PCM stream. Fields below the mutex line are written under stream_mutex; the ring is lock-free
 * (the owner writes, the audio task reads) and its storage is freed only by the audio task. */
typedef struct {
    bool open;
    bool closing;
    bool drain;
    uint32_t owner;
    uint32_t generation;
    uint32_t sample_rate;
    uint8_t channels;
    uint32_t gain_q15;
    uint8_t *storage;
    roundie_ring_t ring;
    roundie_playback_t playback;
    bool codec_open;
    const roundie_audio_client_t *client; /* NULL for a system or ABI 3 stream */
    uint32_t context;
    uint32_t end_reason;    /* set by an end, a preemption or a dead owner; 0: the caller's */
    uint8_t reported_phase; /* audio task only: the last phase given to the client */
} stream_t;

static stream_t stream;
static uint32_t generation_counter;
static SemaphoreHandle_t stream_mutex;
static uint32_t total_underruns;
static uint32_t total_pauses;
#define MUTEX_WAIT_MS 50
/* 10 ms: one tick at CONFIG_FREERTOS_HZ=100. pdMS_TO_TICKS() of a shorter time is 0,
 * which turns a wait into a busy loop that starves lower-priority tasks such as the GUI. */
#define POLL_TICKS pdMS_TO_TICKS(10)

static esp_err_t fail(const char *step, esp_err_t error)
{
    portENTER_CRITICAL(&status_lock);
    status.init_error = error;
    status.init_step = step;
    portEXIT_CRITICAL(&status_lock);
    ESP_LOGE(TAG, "%s: %s", step, esp_err_to_name(error));
    return error;
}

static void count_error(void)
{
    portENTER_CRITICAL(&status_lock);
    status.errors++;
    portEXIT_CRITICAL(&status_lock);
}

/* esp_codec_dev 1.6.2 marks the device open before it configures the codec
 * (set_fs, enable over I2C); a failed open stays half open and the next open
 * returns OK without configuring anything. Close it on failure, and log
 * which step failed so a session that ends FAILED can be traced. */
static bool codec_open(esp_codec_dev_sample_info_t *format, const char *what)
{
    int result = esp_codec_dev_open(device, format);
    if (result != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "%s: codec open failed (%d)", what, result);
        esp_codec_dev_close(device);
        return false;
    }
    return true;
}

/* One note through the open codec. False after a write failure. */
/* Audio task only: the pending sound's request time, 0 once reported. */
static int64_t sound_requested_us;

static bool play_note(uint32_t frequency_hz, uint32_t duration_ms, uint32_t sample_rate, int16_t *chunk)
{
    roundie_tone_t tone;
    if (roundie_tone_init(&tone, frequency_hz, sample_rate, duration_ms, TONE_AMPLITUDE) == 0) {
        return true;
    }
    while (!atomic_load(&stop_requested)) {
        uint32_t frames = roundie_tone_fill(&tone, chunk, CHUNK_FRAMES);
        if (frames == 0) {
            break;
        }
        if (esp_codec_dev_write(device, chunk, (int)(frames * 2U * sizeof(int16_t))) != ESP_CODEC_DEV_OK) {
            count_error();
            return false;
        }
        /* Request to the first samples handed to I2S (E4c: 250 ms). */
        if (sound_requested_us != 0) {
            ESP_LOGI(TAG, "sound start %lld us", (long long)(esp_timer_get_time() - sound_requested_us));
            sound_requested_us = 0;
        }
    }
    return true;
}

static void play(const tone_request_t *request)
{
    uint8_t volume = (uint8_t)((uint32_t)request->volume_percent * ROUNDIE_AUDIO_MAX_PERCENT / 100U);
    portENTER_CRITICAL(&status_lock);
    status.playing = true;
    status.last_volume = volume;
    portEXIT_CRITICAL(&status_lock);
    sound_requested_us = request->requested_us;

    /* While a capture session records, the sound plays at its rate: the
     * clocks are shared (section 12.7). */
    uint32_t sample_rate = roundie_audio_rate_claim_sound(ROUNDIE_AUDIO_SAMPLE_RATE);
    esp_codec_dev_sample_info_t format = {
        .bits_per_sample = 16,
        .channel = 2,
        .sample_rate = sample_rate,
    };
    /* Opening the codec also switches the amplifier on and enables I2S. */
    if (!codec_open(&format, "tone")) {
        count_error();
    } else {
        if (esp_codec_dev_set_out_vol(device, (float)volume) != ESP_CODEC_DEV_OK) {
            count_error();
        }
        EXT_RAM_BSS_ATTR static int16_t chunk[2U * CHUNK_FRAMES];
        if (request->melody) {
            for (size_t index = 0; index < sizeof(melody) / sizeof(melody[0]) && !atomic_load(&stop_requested); index++) {
                if (!play_note(melody[index].frequency_hz, melody[index].duration_ms, sample_rate, chunk)) {
                    break;
                }
                memset(chunk, 0, sizeof(chunk));
                esp_codec_dev_write(device, chunk, (int)(NOTE_GAP_FRAMES * 2U * sizeof(int16_t)));
            }
        } else {
            play_note(request->frequency_hz, request->duration_ms, sample_rate, chunk);
        }
        /* A little silence keeps the end from being cut by the close. */
        memset(chunk, 0, sizeof(chunk));
        esp_codec_dev_write(device, chunk, (int)sizeof(chunk));
        esp_codec_dev_close(device);
    }
    roundie_audio_rate_release(false);
    portENTER_CRITICAL(&status_lock);
    status.playing = false;
    status.plays++;
    portEXIT_CRITICAL(&status_lock);
}

bool roundie_audio_valid_rate(uint32_t rate)
{
    return rate == 8000U || rate == 16000U || rate == 24000U || rate == 32000U || rate == 48000U;
}

bool roundie_audio_rate_claim(bool input, uint32_t rate)
{
    portENTER_CRITICAL(&rate_lock);
    uint32_t other = input ? output_rate : input_rate;
    bool claimed = other == 0 || other == rate;
    if (claimed) {
        if (input) {
            input_rate = rate;
        } else {
            output_rate = rate;
        }
    }
    portEXIT_CRITICAL(&rate_lock);
    return claimed;
}

void roundie_audio_rate_release(bool input)
{
    portENTER_CRITICAL(&rate_lock);
    if (input) {
        input_rate = 0;
    } else {
        output_rate = 0;
    }
    portEXIT_CRITICAL(&rate_lock);
}

uint32_t roundie_audio_rate_claim_sound(uint32_t preferred)
{
    portENTER_CRITICAL(&rate_lock);
    output_rate = input_rate != 0 ? input_rate : preferred;
    uint32_t rate = output_rate;
    portEXIT_CRITICAL(&rate_lock);
    return rate;
}

bool roundie_audio_rate_conflict(bool input, uint32_t rate)
{
    portENTER_CRITICAL(&rate_lock);
    uint32_t other = input ? output_rate : input_rate;
    portEXIT_CRITICAL(&rate_lock);
    return other != 0 && other != rate;
}

static uint8_t codec_volume_for_master(void)
{
    return (uint8_t)((uint32_t)atomic_load(&master_percent) * ROUNDIE_AUDIO_MAX_PERCENT / 100U);
}

/* Audio task only. Gives the codec and the ring back and clears the stream;
 * then tells the client why it ended (its own reason wins over `reason`). */
static void stream_release(uint32_t reason)
{
    if (stream.codec_open) {
        EXT_RAM_BSS_ATTR static int16_t silence[2U * CHUNK_FRAMES];
        memset(silence, 0, sizeof(silence));
        esp_codec_dev_write(device, silence, (int)sizeof(silence));
        esp_codec_dev_close(device);
        stream.codec_open = false;
    }
    roundie_audio_rate_release(false);
    xSemaphoreTake(stream_mutex, portMAX_DELAY);
    const roundie_audio_client_t *client = stream.client;
    uint32_t context = stream.context;
    uint32_t underruns = stream.playback.underruns;
    if (stream.end_reason != 0) {
        reason = stream.end_reason;
    }
    stream.client = NULL;
    stream.context = 0;
    stream.end_reason = 0;
    total_underruns += stream.playback.underruns;
    total_pauses += stream.playback.pauses;
    heap_caps_free(stream.storage);
    stream.storage = NULL;
    stream.open = false;
    stream.closing = false;
    stream.drain = false;
    stream.owner = 0;
    portENTER_CRITICAL(&status_lock);
    status.playing = false;
    status.plays++;
    portEXIT_CRITICAL(&status_lock);
    if (handover) {
        handover = false; /* busy stays: the preempting sound plays next */
    } else {
        atomic_store(&busy, false);
    }
    xSemaphoreGive(stream_mutex);
    if (client != NULL) {
        client->ended(context, reason, underruns);
    }
}

/* Stops asked for by handle, set before the mutex is tried: a caller that
 * times out on it still stops the stream (F13). */
static _Atomic uint32_t end_request;
static _Atomic uint32_t end_request_reason;
static _Atomic uint32_t close_request; /* without draining */

/* Audio task only, no lock held. */
static void stream_apply_requests(void)
{
    bool end = atomic_load(&end_request) == stream.generation;
    bool close = atomic_load(&close_request) == stream.generation;
    /* A closing stream that drains can still be ended. */
    if ((!end && !close) || (stream.closing && !stream.drain)) {
        return;
    }
    xSemaphoreTake(stream_mutex, portMAX_DELAY);
    if (!stream.closing || stream.drain) {
        stream.closing = true;
        stream.drain = false;
        if (end) {
            stream.end_reason = atomic_load(&end_request_reason);
        }
    }
    xSemaphoreGive(stream_mutex);
}

/* Audio task only, no lock held: a session whose owner is gone ends. */
static void stream_check_owner(void)
{
    if (stream.client == NULL || stream.closing || stream.client->alive(stream.context)) {
        return;
    }
    xSemaphoreTake(stream_mutex, portMAX_DELAY);
    if (!stream.closing) {
        stream.closing = true;
        stream.drain = false;
        stream.end_reason = ROUNDIE_AUDIO_END_CLOSED;
    }
    xSemaphoreGive(stream_mutex);
}

/* Audio task only, no lock held. */
static void stream_report_phase(void)
{
    uint8_t phase = (uint8_t)stream.playback.phase;
    if (stream.client != NULL && phase != stream.reported_phase) {
        stream.reported_phase = phase;
        stream.client->phase(stream.context, phase, stream.playback.underruns);
    }
}

/* Audio task only: decides and plays chunks until it has to wait. */
static void stream_service(void)
{
    EXT_RAM_BSS_ATTR static int16_t stereo[2U * CHUNK_FRAMES];
    EXT_RAM_BSS_ATTR static int16_t pcm[2U * CHUNK_FRAMES];
    const size_t chunk_bytes = (size_t)CHUNK_FRAMES * stream.channels * sizeof(int16_t);
    for (;;) {
        /* Every chunk: a long stream must notice a stop (F14). */
        stream_apply_requests();
        stream_check_owner();
        if (stream.closing && !stream.drain) {
            stream_release(ROUNDIE_AUDIO_END_CLOSED);
            return;
        }
        stream.playback.drain = stream.closing && stream.drain;
        roundie_playback_action_t action = roundie_playback_step(&stream.playback, roundie_ring_used(&stream.ring),
                                                                 chunk_bytes, esp_timer_get_time());
        if (action == ROUNDIE_PLAYBACK_ACTION_START) {
            esp_codec_dev_sample_info_t format = {
                .bits_per_sample = 16,
                .channel = 2,
                .sample_rate = stream.sample_rate,
            };
            uint8_t volume = codec_volume_for_master();
            if (!codec_open(&format, "stream")) {
                count_error();
                stream_release(ROUNDIE_AUDIO_END_FAILED);
                return;
            }
            stream.codec_open = true;
            portENTER_CRITICAL(&status_lock);
            status.playing = true;
            status.last_volume = volume;
            portEXIT_CRITICAL(&status_lock);
            if (esp_codec_dev_set_out_vol(device, (float)volume) != ESP_CODEC_DEV_OK) {
                count_error();
            }
            action = ROUNDIE_PLAYBACK_ACTION_PLAY;
        }
        if (action == ROUNDIE_PLAYBACK_ACTION_PLAY) {
            size_t got = roundie_ring_read(&stream.ring, pcm, chunk_bytes);
            uint32_t frames = (uint32_t)(got / ((size_t)stream.channels * sizeof(int16_t)));
            roundie_pcm_to_stereo(pcm, frames, stream.channels, stream.gain_q15, stereo);
            int written = frames > 0 ? esp_codec_dev_write(device, stereo, (int)(frames * 2U * sizeof(int16_t))) :
                ESP_CODEC_DEV_OK;
            if (written != ESP_CODEC_DEV_OK) {
                ESP_LOGE(TAG, "stream: codec write failed (%d)", written);
                count_error();
                stream_release(ROUNDIE_AUDIO_END_FAILED);
                return;
            }
        } else if (action == ROUNDIE_PLAYBACK_ACTION_SILENCE) {
            memset(stereo, 0, sizeof(stereo));
            int written = esp_codec_dev_write(device, stereo, (int)sizeof(stereo));
            if (written != ESP_CODEC_DEV_OK) {
                ESP_LOGE(TAG, "stream: codec silence write failed (%d)", written);
                count_error();
                stream_release(ROUNDIE_AUDIO_END_FAILED);
                return;
            }
        } else if (action == ROUNDIE_PLAYBACK_ACTION_PAUSE) {
            esp_codec_dev_close(device);
            stream.codec_open = false;
            portENTER_CRITICAL(&status_lock);
            status.playing = false;
            portEXIT_CRITICAL(&status_lock);
        } else if (action == ROUNDIE_PLAYBACK_ACTION_FINISH) {
            stream_release(ROUNDIE_AUDIO_END_DRAINED);
            return;
        } else {
            stream_report_phase();
            return; /* WAIT: look at the queue again after one tick */
        }
        stream_report_phase();
    }
}

static bool preempt_session_locked(void);

/* Audio task only. A running tone or melody was asked to stop; an application
 * stream is preempted; a stream that is still opening is preempted on a later
 * pass. */
static void alarm_service(void)
{
    xSemaphoreTake(stream_mutex, portMAX_DELAY);
    if (preempt_session_locked()) {
        atomic_store(&alarm_pending, false);
        atomic_store(&stop_requested, false);
        xQueueOverwrite(requests, &alarm_request);
        xSemaphoreGive(stream_mutex);
        return;
    }
    xSemaphoreGive(stream_mutex);
    bool expected = false;
    if (!atomic_compare_exchange_strong(&busy, &expected, true)) {
        return;
    }
    tone_request_t request = alarm_request;
    atomic_store(&alarm_pending, false);
    atomic_store(&stop_requested, false);
    play(&request);
    atomic_store(&stop_requested, false);
    atomic_store(&busy, false);
}

static void audio_task(void *argument)
{
    (void)argument;
    tone_request_t request;
    for (;;) {
        TickType_t wait = stream.open || atomic_load(&alarm_pending) ? POLL_TICKS : portMAX_DELAY;
        if (xQueueReceive(requests, &request, wait) == pdTRUE && !request.wake) {
            if (stream.open) {
                stream_service(); /* a preempted session: released before the sound */
            }
            play(&request);
            atomic_store(&stop_requested, false);
            atomic_store(&busy, false);
        }
        if (stream.open) {
            stream_service();
        }
        if (atomic_load(&alarm_pending)) {
            alarm_service();
        }
    }
}

/* Under stream_mutex: an application session ends and hands the speaker
 * over (section 12.7: a system sound outranks a foreground application). */
static bool preempt_session_locked(void)
{
    if (!stream.open || stream.client == NULL || handover) {
        return false;
    }
    stream.closing = true;
    stream.drain = false;
    stream.end_reason = ROUNDIE_AUDIO_END_PREEMPTED;
    handover = true;
    return true;
}

static esp_err_t request_sound(const tone_request_t *sound)
{
    tone_request_t stamped = *sound;
    stamped.requested_us = esp_timer_get_time();
    const tone_request_t *request = &stamped;
    bool expected = false;
    if (atomic_compare_exchange_strong(&busy, &expected, true)) {
        atomic_store(&stop_requested, false);
        if (xQueueSend(requests, request, 0) != pdTRUE) {
            atomic_store(&busy, false);
            return ESP_ERR_INVALID_STATE;
        }
        return ESP_OK;
    }
    if (stream_mutex == NULL || xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    bool preempted = preempt_session_locked();
    if (preempted) {
        atomic_store(&stop_requested, false);
        /* Replaces a pending wake: the request wakes the task too. */
        xQueueOverwrite(requests, request);
    }
    xSemaphoreGive(stream_mutex);
    return preempted ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t roundie_audio_init(roundie_board_t *board)
{
    status.init_step = "start";
    roundie_board_speaker_t speaker;
    esp_err_t error = roundie_board_speaker_start(board, ROUNDIE_AUDIO_SAMPLE_RATE, &speaker);
    /* One failed I2C or I2S step must not mute the alarms until the next boot (F32). */
    for (unsigned attempt = 1; error != ESP_OK && attempt < 3U; attempt++) {
        ESP_LOGW(TAG, "Speaker start: %s at %s, retrying", esp_err_to_name(error), speaker.failed_step);
        vTaskDelay(pdMS_TO_TICKS(100));
        error = roundie_board_speaker_start(board, ROUNDIE_AUDIO_SAMPLE_RATE, &speaker);
    }
    status.codec_ack = speaker.codec_ack;
    memcpy(status.codec_id, speaker.codec_id, sizeof(status.codec_id));
    if (error != ESP_OK) {
        return fail(speaker.failed_step, error);
    }
    audio_board = board;
    device = speaker.device;
    stream_mutex = xSemaphoreCreateMutex();
    requests = xQueueCreate(1, sizeof(tone_request_t));
    if (stream_mutex == NULL || requests == NULL || xTaskCreate(audio_task, "audio", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        return fail("audio task", ESP_ERR_NO_MEM);
    }
    portENTER_CRITICAL(&status_lock);
    status.initialized = true;
    status.init_error = ESP_OK;
    status.init_step = "ok";
    portEXIT_CRITICAL(&status_lock);
    ESP_LOGI(TAG, "Speaker ready, cap %u%%", ROUNDIE_AUDIO_MAX_PERCENT);
    roundie_audio_capture_start(board); /* its failure leaves the speaker working */
    return ESP_OK;
}

esp_err_t roundie_audio_play_tone(uint32_t frequency_hz, uint32_t duration_ms, uint8_t volume_percent)
{
    if (!status.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (frequency_hz < ROUNDIE_TONE_MIN_HZ || frequency_hz > ROUNDIE_TONE_MAX_HZ || duration_ms < 10U ||
        duration_ms > TONE_MAX_MS || volume_percent > 100U) {
        return ESP_ERR_INVALID_ARG;
    }
    const tone_request_t request = {frequency_hz, duration_ms, volume_percent, false, false, 0};
    return request_sound(&request);
}

esp_err_t roundie_audio_play_melody(uint8_t volume_percent)
{
    if (!status.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (volume_percent > 100U) {
        return ESP_ERR_INVALID_ARG;
    }
    const tone_request_t request = {0, 0, volume_percent, true, false, 0};
    return request_sound(&request);
}

esp_err_t roundie_audio_play_alarm(uint32_t frequency_hz, uint32_t duration_ms, uint8_t volume_percent)
{
    esp_err_t error = roundie_audio_play_tone(frequency_hz, duration_ms, volume_percent);
    if (error != ESP_ERR_INVALID_STATE || !status.initialized) {
        return error;
    }
    alarm_request = (tone_request_t){frequency_hz, duration_ms, volume_percent, false, false, esp_timer_get_time()};
    atomic_store(&alarm_pending, true);
    atomic_store(&stop_requested, true); /* cuts a system tone or the melody */
    const tone_request_t wake = {.wake = true};
    (void)xQueueSend(requests, &wake, 0); /* a full queue wakes the task too */
    return ESP_OK;
}

void roundie_audio_stop(void)
{
    atomic_store(&alarm_pending, false);
    atomic_store(&stop_requested, true);
}

esp_err_t roundie_audio_read_register(uint8_t reg, uint8_t *value)
{
    if (audio_board == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return roundie_board_speaker_read_register(audio_board, reg, value);
}

bool roundie_audio_busy(void)
{
    return atomic_load(&busy) || atomic_load(&alarm_pending);
}

void roundie_audio_status(roundie_audio_status_t *out)
{
    portENTER_CRITICAL(&status_lock);
    *out = status;
    portEXIT_CRITICAL(&status_lock);
    out->stream_open = stream.open;
    out->stream_phase = (uint8_t)stream.playback.phase;
    out->ring_used = stream.open ? (uint32_t)roundie_ring_used(&stream.ring) : 0;
    out->underruns = total_underruns + (stream.open ? stream.playback.underruns : 0);
    out->pauses = total_pauses + (stream.open ? stream.playback.pauses : 0);
    out->master_percent = atomic_load(&master_percent);
    roundie_audio_capture_status(out);
}

void roundie_audio_set_master(uint8_t percent)
{
    atomic_store(&master_percent, percent > 100U ? 100U : percent);
}

roundie_audio_stream_t roundie_audio_stream_open(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                                 uint8_t volume_percent)
{
    return roundie_audio_stream_open_client(owner, sample_rate, channels, volume_percent, NULL, 0);
}

roundie_audio_stream_t roundie_audio_stream_open_client(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                                        uint8_t volume_percent, const roundie_audio_client_t *client,
                                                        uint32_t context)
{
    if (!status.initialized || !roundie_audio_valid_rate(sample_rate) || (channels != 1U && channels != 2U) ||
        volume_percent > 100U) {
        return 0;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&busy, &expected, true)) {
        return 0;
    }
    /* Held from here until stream_release(): a capture at another rate is refused meanwhile. */
    if (!roundie_audio_rate_claim(false, sample_rate)) {
        atomic_store(&busy, false);
        return 0;
    }
    uint8_t *storage = heap_caps_malloc(ROUNDIE_AUDIO_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == NULL || xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        heap_caps_free(storage);
        roundie_audio_rate_release(false);
        atomic_store(&busy, false);
        return 0;
    }
    stream.storage = storage;
    roundie_ring_init(&stream.ring, storage, ROUNDIE_AUDIO_RING_BYTES);
    stream.owner = owner;
    stream.sample_rate = sample_rate;
    stream.channels = channels;
    stream.gain_q15 = (uint32_t)volume_percent * 32768U / 100U;
    stream.closing = false;
    stream.drain = false;
    stream.codec_open = false;
    stream.client = client;
    stream.context = context;
    stream.end_reason = 0;
    stream.reported_phase = (uint8_t)ROUNDIE_PLAYBACK_WAITING;
    size_t prebuffer = (size_t)sample_rate * channels * sizeof(int16_t) * ROUNDIE_AUDIO_PREBUFFER_MS / 1000U;
    if (prebuffer > ROUNDIE_AUDIO_RING_BYTES / 2U) {
        prebuffer = ROUNDIE_AUDIO_RING_BYTES / 2U; /* 48 kHz stereo: 100 ms would not fit, playback never starts */
    }
    roundie_playback_init(&stream.playback, prebuffer, (int64_t)ROUNDIE_AUDIO_PAUSE_AFTER_MS * 1000);
    stream.generation = ++generation_counter;
    if (stream.generation == 0) {
        stream.generation = ++generation_counter;
    }
    stream.open = true;
    uint32_t handle = stream.generation;
    xSemaphoreGive(stream_mutex);
    /* The task may be blocked with no timeout: wake it. The queue is empty because busy was free. */
    const tone_request_t wake = {.wake = true};
    xQueueSend(requests, &wake, 0);
    return handle;
}

int32_t roundie_audio_stream_write(roundie_audio_stream_t handle, const void *pcm, uint32_t bytes)
{
    if (handle == 0 || pcm == NULL || stream_mutex == NULL || xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return -1;
    }
    int32_t accepted = -1;
    if (stream.open && !stream.closing && stream.generation == handle) {
        /* Whole samples only, so a mono or stereo frame never splits. */
        uint32_t frame_bytes = (uint32_t)stream.channels * (uint32_t)sizeof(int16_t);
        uint32_t whole = bytes - bytes % frame_bytes;
        accepted = (int32_t)roundie_ring_write(&stream.ring, pcm, whole);
    }
    xSemaphoreGive(stream_mutex);
    return accepted;
}

int32_t roundie_audio_stream_writable(roundie_audio_stream_t handle)
{
    if (handle == 0 || stream_mutex == NULL || xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return -1;
    }
    int32_t free_bytes = -1;
    if (stream.open && !stream.closing && stream.generation == handle) {
        uint32_t frame_bytes = (uint32_t)stream.channels * (uint32_t)sizeof(int16_t);
        uint32_t space = (uint32_t)roundie_ring_free(&stream.ring);
        free_bytes = (int32_t)(space - space % frame_bytes);
    }
    xSemaphoreGive(stream_mutex);
    return free_bytes;
}

void roundie_audio_stream_close(roundie_audio_stream_t handle, bool drain)
{
    if (handle == 0 || stream_mutex == NULL) {
        return;
    }
    if (xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        /* The drain is given up rather than the close. */
        atomic_store(&close_request, handle);
        return;
    }
    if (stream.open && stream.generation == handle) {
        stream.drain = drain;
        stream.closing = true;
    }
    xSemaphoreGive(stream_mutex);
}

void roundie_audio_stream_end(roundie_audio_stream_t handle, uint32_t reason)
{
    if (handle == 0 || stream_mutex == NULL) {
        return;
    }
    atomic_store(&end_request_reason, reason);
    atomic_store(&end_request, handle);
    if (xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return; /* the audio task applies the request */
    }
    if (stream.open && stream.generation == handle && stream.end_reason == 0) {
        stream.drain = false;
        stream.closing = true;
        stream.end_reason = reason;
    }
    xSemaphoreGive(stream_mutex);
}

bool roundie_audio_stream_info(roundie_audio_stream_t handle, roundie_audio_stream_info_t *out)
{
    memset(out, 0, sizeof(*out));
    if (handle == 0 || stream_mutex == NULL || xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    bool found = stream.open && stream.generation == handle;
    if (found) {
        uint32_t frame_bytes = (uint32_t)stream.channels * (uint32_t)sizeof(int16_t);
        uint32_t space = (uint32_t)roundie_ring_free(&stream.ring);
        out->phase = (uint8_t)stream.playback.phase;
        out->closing = stream.closing;
        out->buffered = (uint32_t)roundie_ring_used(&stream.ring);
        out->writable = stream.closing ? 0 : space - space % frame_bytes;
        out->underruns = stream.playback.underruns;
    }
    xSemaphoreGive(stream_mutex);
    return found;
}

static bool stream_release_owner(uint32_t owner, uint32_t timeout_ms);

bool roundie_audio_release_owner(uint32_t owner, uint32_t timeout_ms)
{
    /* Both waits are bounded; together at most twice timeout_ms. */
    bool stream_released = stream_release_owner(owner, timeout_ms);
    bool capture_released = roundie_audio_capture_release_owner(owner, timeout_ms);
    return stream_released && capture_released;
}

static bool stream_release_owner(uint32_t owner, uint32_t timeout_ms)
{
    if (stream_mutex == NULL) {
        return true; /* audio never initialised: nobody owns a stream */
    }
    if (xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) != pdTRUE) {
        return false;
    }
    bool mine = stream.open && stream.owner == owner;
    if (mine) {
        stream.drain = false;
        stream.closing = true;
    }
    xSemaphoreGive(stream_mutex);
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (mine) {
        if (xSemaphoreTake(stream_mutex, pdMS_TO_TICKS(MUTEX_WAIT_MS)) == pdTRUE) {
            bool still = stream.open && stream.owner == owner;
            xSemaphoreGive(stream_mutex);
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

#if CONFIG_ROUNDIE_DEV_AUDIO
typedef struct {
    uint32_t frequency_hz;
    uint32_t duration_ms;
    uint8_t volume_percent;
    uint32_t stall_ms;
} selftest_t;

static _Atomic bool selftest_running;

static void selftest_task(void *argument)
{
    selftest_t test = *(selftest_t *)argument;
    heap_caps_free(argument);
    roundie_audio_stream_t handle = roundie_audio_stream_open(ROUNDIE_AUDIO_OWNER_DIAGNOSTIC, ROUNDIE_AUDIO_SAMPLE_RATE, 2, test.volume_percent);
    if (handle != 0) {
        roundie_tone_t tone;
        EXT_RAM_BSS_ATTR static int16_t buffer[2U * CHUNK_FRAMES];
        roundie_tone_init(&tone, test.frequency_hz, ROUNDIE_AUDIO_SAMPLE_RATE, test.duration_ms, TONE_AMPLITUDE);
        uint32_t half = tone.total_frames / 2U;
        bool stalled = test.stall_ms == 0;
        while (tone.frames_left > 0) {
            if (!stalled && tone.frames_done >= half) {
                stalled = true;
                vTaskDelay(pdMS_TO_TICKS(test.stall_ms)); /* the producer goes quiet: an underrun */
            }
            uint32_t frames = roundie_tone_fill(&tone, buffer, CHUNK_FRAMES);
            const uint8_t *cursor = (const uint8_t *)buffer;
            uint32_t left = frames * 4U;
            while (left > 0) {
                int32_t put = roundie_audio_stream_write(handle, cursor, left);
                if (put < 0) {
                    left = 0;
                    break;
                }
                cursor += put;
                left -= (uint32_t)put;
                if (left > 0) {
                    vTaskDelay(POLL_TICKS); /* the ring is full: wait for the consumer */
                }
            }
        }
        roundie_audio_stream_close(handle, true);
    }
    atomic_store(&selftest_running, false);
    vTaskDelete(NULL);
}

esp_err_t roundie_audio_stream_selftest(uint32_t frequency_hz, uint32_t duration_ms, uint8_t volume_percent,
                                        uint32_t stall_ms)
{
    if (!status.initialized || atomic_load(&busy)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (frequency_hz < ROUNDIE_TONE_MIN_HZ || frequency_hz > ROUNDIE_TONE_MAX_HZ || duration_ms < 100U ||
        duration_ms > TONE_MAX_MS || volume_percent > 100U || stall_ms > 3000U) {
        return ESP_ERR_INVALID_ARG;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&selftest_running, &expected, true)) {
        return ESP_ERR_INVALID_STATE;
    }
    selftest_t *test = heap_caps_malloc(sizeof(*test), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (test == NULL) {
        atomic_store(&selftest_running, false);
        return ESP_ERR_NO_MEM;
    }
    *test = (selftest_t){frequency_hz, duration_ms, volume_percent, stall_ms};
    if (xTaskCreate(selftest_task, "audio_feed", 3072, test, 2, NULL) != pdPASS) {
        heap_caps_free(test);
        atomic_store(&selftest_running, false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
#endif
