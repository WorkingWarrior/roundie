#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

/* Speaker output (docs/audio.md): the board's codec device (roundie_board_speaker_start;
 * on the 1.85B the ES8311 and the NS4150B amplifier). A system audio task owns it;
 * nothing else touches it. */

typedef struct roundie_board roundie_board_t; /* roundie_board.h */

#define ROUNDIE_AUDIO_MAX_PERCENT 50U /* system cap on the codec output volume, an assumption */
#define ROUNDIE_AUDIO_SAMPLE_RATE 16000U       /* tones and the melody */
#define ROUNDIE_AUDIO_RING_BYTES 16384U         /* the stream's PCM ring, a power of two */
#define ROUNDIE_AUDIO_PREBUFFER_MS 100U         /* buffered before playback starts or resumes */
#define ROUNDIE_AUDIO_CHUNK_FRAMES 256U         /* a stream plays this many frames at a time */
#define ROUNDIE_AUDIO_PAUSE_AFTER_MS 500U       /* an underrun this long closes the codec and the amplifier */
#define ROUNDIE_AUDIO_MASTER_DEFAULT 70U        /* system volume, a share of the cap */
#define ROUNDIE_AUDIO_OWNER_DIAGNOSTIC UINT32_MAX /* RA1 self-test; application instances never reach it */

/* Stream handles are generation counters: 0 is never valid, a stale one is refused. */
typedef uint32_t roundie_audio_stream_t;

typedef struct {
    bool initialized;
    esp_err_t init_error;      /* first failure, ESP_OK when initialised */
    const char *init_step;     /* the step that failed, or "ok" */
    bool codec_ack;            /* the codec answered on its control bus */
    uint8_t codec_id[3];       /* board-defined identity (1.85B: ES8311 registers 0xFD..0xFF) */
    bool playing;
    uint32_t plays;            /* tones that ran to their end or were stopped */
    uint32_t errors;           /* codec open, volume or write failures */
    uint8_t last_volume;       /* codec volume of the last tone or stream after the cap */
    bool stream_open;
    uint8_t stream_phase;      /* roundie_playback_phase_t */
    uint32_t ring_used;        /* bytes buffered */
    uint32_t underruns;        /* playing to underrun transitions, all streams */
    uint32_t pauses;           /* underruns that closed the codec */
    uint8_t master_percent;
    /* Microphone input (capture.c); absent when the board has none. */
    bool capture_ready;
    const char *capture_step;  /* the step that failed, or "ok" */
    bool capture_ack;          /* the input codec answered on its control bus */
    uint8_t capture_id[2];     /* board-defined identity (1.85B: ES7210 registers 0x3D, 0x3E) */
    uint8_t microphones;
    bool capture_open;
    uint32_t captures;         /* sessions ended */
    uint32_t capture_overruns; /* chunks dropped on a full ring, all sessions */
    uint32_t capture_errors;   /* codec open or read failures */
} roundie_audio_status_t;

/* Once, after roundie_board_start(), on a board with ROUNDIE_BOARD_CAP_SPEAKER; not in
 * Safe Mode. Failure leaves audio unavailable and does not affect anything else. */
esp_err_t roundie_audio_init(roundie_board_t *board);
/* A tone from the system. volume_percent 0..100 is a share of the system cap.
 * Refused while a tone or a stream without a client plays, or when audio is
 * unavailable; an application session gives way (ROUNDIE_AUDIO_END_PREEMPTED). */
esp_err_t roundie_audio_play_tone(uint32_t frequency_hz, uint32_t duration_ms, uint8_t volume_percent);
/* Development: a built-in single-voice melody (the theme of Pachelbel's Canon, simplified,
 * about 19 s) so the output can be judged by ear. Same volume rule as a tone. */
esp_err_t roundie_audio_play_melody(uint8_t volume_percent);

/* A tone that is not refused while the speaker is taken: it cuts a system
 * tone, preempts an application stream, or plays as soon as the codec is free.
 * A diagnostic stream is left to finish first. One caller task. */
esp_err_t roundie_audio_play_alarm(uint32_t frequency_hz, uint32_t duration_ms, uint8_t volume_percent);
/* A PCM stream: 16-bit samples, mono or stereo, at 8, 16, 24, 32 or 48 kHz. One stream at a
 * time, never together with a tone. The owner is an opaque number (an application
 * instance); volume_percent is a software gain on the samples. The prebuffer is 100 ms,
 * at most half the ring (85 ms of ring in all at 48 kHz stereo). write copies into a ring
 * and never blocks: it returns the bytes accepted (0 when full) or -1 for a stale or
 * closed handle. Playback starts once the prebuffer is full; a drained ring plays
 * silence, then pauses. Returns 0 when refused. */
roundie_audio_stream_t roundie_audio_stream_open(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                                 uint8_t volume_percent);
int32_t roundie_audio_stream_write(roundie_audio_stream_t stream, const void *pcm, uint32_t bytes);
/* Bytes a write would accept now (whole frames), or -1 for a stale or closing handle. */
int32_t roundie_audio_stream_writable(roundie_audio_stream_t stream);
/* Asynchronous. drain plays what is buffered first; otherwise it is dropped at once. */
void roundie_audio_stream_close(roundie_audio_stream_t stream, bool drain);
/* An application session (ABI 4 audio_out). The callbacks run on the audio
 * task with no audio lock held and get back the context given at open:
 * phase on each playback phase change, alive before each service pass (false
 * ends the session, ROUNDIE_AUDIO_END_CLOSED), ended exactly once after the
 * stream was released. A session gives way to a system tone or melody, which
 * ends it with ROUNDIE_AUDIO_END_PREEMPTED. */
#define ROUNDIE_AUDIO_END_DRAINED 1U   /* closed with drain, all played */
#define ROUNDIE_AUDIO_END_CLOSED 2U    /* closed without drain, or the owner is gone */
#define ROUNDIE_AUDIO_END_PREEMPTED 3U /* a system sound took the speaker */
#define ROUNDIE_AUDIO_END_FAILED 4U    /* codec open or write failed */
/* Other values are the caller's, through roundie_audio_stream_end(). */
typedef struct {
    void (*phase)(uint32_t context, uint8_t phase, uint32_t underruns); /* roundie_playback_phase_t */
    bool (*alive)(uint32_t context);
    void (*ended)(uint32_t context, uint32_t reason, uint32_t underruns);
} roundie_audio_client_t;
roundie_audio_stream_t roundie_audio_stream_open_client(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                                        uint8_t volume_percent, const roundie_audio_client_t *client,
                                                        uint32_t context);
/* Asynchronous, no drain: the client's ended() gets `reason`. */
void roundie_audio_stream_end(roundie_audio_stream_t stream, uint32_t reason);
typedef struct {
    uint8_t phase;      /* roundie_playback_phase_t */
    bool closing;
    uint32_t buffered;  /* bytes in the ring */
    uint32_t writable;  /* whole frames' bytes a write would accept */
    uint32_t underruns; /* of this stream */
} roundie_audio_stream_info_t;
/* False for a stale or closed handle. */
bool roundie_audio_stream_info(roundie_audio_stream_t stream, roundie_audio_stream_info_t *out);
/* Discards the owner's stream and capture session and waits (bounded) until
 * the tasks released them. True when the owner has neither afterwards. For an
 * application unload. */
bool roundie_audio_release_owner(uint32_t owner, uint32_t timeout_ms);
/* System volume as a share of the cap, applied when a stream or tone opens the codec. */
void roundie_audio_set_master(uint8_t percent);
#if CONFIG_ROUNDIE_DEV_AUDIO
/* Development: a producer task writes a tone into a stream, stalls for stall_ms in the
 * middle to provoke an underrun, then closes with drain. */
esp_err_t roundie_audio_stream_selftest(uint32_t frequency_hz, uint32_t duration_ms, uint8_t volume_percent,
                                        uint32_t stall_ms);
#endif
/* Microphone capture (docs/device-services.md 12.8): one session at a time,
 * 16-bit PCM, mono (the first microphone) or stereo (first left, second
 * right), at a rate the speaker accepts. Input and output share the I2S
 * clocks: a session is refused while the speaker runs at another rate, and a
 * stream at another rate is refused while a session records; tones play at
 * the session's rate. A task reads CHUNK_FRAMES frames at a time into a ring
 * of CAPTURE_RING_BYTES; when a chunk does not fit it is dropped and counted
 * as an overrun. Client callbacks run on the capture task with no audio lock
 * held: alive before each chunk (false ends the session, END_CLOSED), chunk
 * after each chunk was stored, ended exactly once after the codec closed and
 * the ring was freed. */
#define ROUNDIE_AUDIO_CAPTURE_RING_BYTES 16384U
/* Frames dropped after each codec open: WARMUP_MS of them, at least
 * WARMUP_MIN_FRAMES. The 1.85B's ES7210 is powered down between sessions; on
 * the next start its output saturates for about 32 ms and the offset then
 * decays with a time constant of about 33 ms at 16 kHz (measured, 30 dB,
 * 0.3.157: block means below 10 LSB after 288-320 ms). The decay follows the
 * codec's high-pass filter, a number of samples: at 8 kHz 320 ms left 69 LSB,
 * hence the minimum, the 5120 frames of 320 ms at 16 kHz. */
#define ROUNDIE_AUDIO_CAPTURE_WARMUP_MS 320U
#define ROUNDIE_AUDIO_CAPTURE_WARMUP_MIN_FRAMES 5120U /* a power of two */
typedef uint32_t roundie_audio_capture_t;
typedef struct {
    uint32_t buffered;  /* bytes in the ring */
    uint32_t overruns;  /* chunks dropped, this session */
    uint32_t frames;    /* frames captured, this session (wraps) */
    uint16_t peak[2];   /* absolute peak of the last chunk per channel (mono: [1] is 0) */
    bool running;       /* the codec delivered a chunk */
    bool closing;
} roundie_audio_capture_info_t;
typedef struct {
    bool (*alive)(uint32_t context);
    void (*chunk)(uint32_t context, const roundie_audio_capture_info_t *info);
    void (*ended)(uint32_t context, uint32_t reason, uint32_t overruns, uint32_t frames);
} roundie_audio_capture_client_t;
/* ESP_OK and a handle; ESP_ERR_NOT_SUPPORTED without a microphone,
 * ESP_ERR_INVALID_ARG for a rate or channel count out of range,
 * ESP_ERR_INVALID_STATE while another session records or the speaker runs at
 * another rate, ESP_ERR_NO_MEM without memory for the ring. */
esp_err_t roundie_audio_capture_open(uint32_t owner, uint32_t sample_rate, uint8_t channels,
                                     const roundie_audio_capture_client_t *client, uint32_t context,
                                     roundie_audio_capture_t *out);
/* The user's microphone switch (section 7.1). While false, open() returns
 * ESP_ERR_NOT_ALLOWED and a running session is ended as closed (audio_in
 * revokes its own first, with its reason). Any task. Allowed at start. */
void roundie_audio_capture_set_allowed(bool allowed);
/* True while the capture path is active: the system's recording indicator.
 * Any task; never blocks for long. */
bool roundie_audio_capture_active(void);
/* Called once, at start: `changed` runs (any task, no lock held, not an ISR)
 * when the answer of active() may have changed. */
void roundie_audio_capture_set_hook(void (*changed)(void));
/* True while the other direction holds the clocks at another rate than
 * `rate` (input true: the speaker; false: a capture session). */
bool roundie_audio_rate_conflict(bool input, uint32_t rate);
/* Copies whole frames, at most capacity bytes; never blocks. -1 for a stale
 * or closing handle. */
int32_t roundie_audio_capture_read(roundie_audio_capture_t capture, void *out, uint32_t capacity);
/* False for a stale handle. */
bool roundie_audio_capture_info(roundie_audio_capture_t capture, roundie_audio_capture_info_t *out);
/* Asynchronous: the client's ended() gets `reason`. */
void roundie_audio_capture_end(roundie_audio_capture_t capture, uint32_t reason);
/* Ends the tone in progress at its next chunk. */
void roundie_audio_stop(void);
bool roundie_audio_busy(void);
/* Development: one codec register over I2C, independent of whether a stream is open. */
esp_err_t roundie_audio_read_register(uint8_t reg, uint8_t *value);
/* Development: one input codec register (1.85B: ES7210); NOT_SUPPORTED without one. */
esp_err_t roundie_audio_capture_read_register(uint8_t reg, uint8_t *value);
esp_err_t roundie_audio_capture_write_register(uint8_t reg, uint8_t value);
void roundie_audio_status(roundie_audio_status_t *out);
