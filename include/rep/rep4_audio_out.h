/* REP ABI 4 audio output service, major 1 (REP_SVC_AUDIO_OUT), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * One session plays 16-bit PCM (mono or stereo, interleaved, native byte
 * order) at a sample rate from describe(). The system owns the speaker: one
 * session at a time in the whole device, never together with a system sound
 * (docs/device-services.md sections 12.6 and 12.7).
 *
 * open() starts a session; it is an operation (core section 8.2.1) whose
 * completion, REP_EVENT_COMPLETED with a rep_audio_out_end_t payload, says
 * why it ended: drained after finish(), or revoked by the system (suspend,
 * stop, a system sound with priority, a codec failure). write() copies into a
 * system ring and never blocks: it returns the bytes accepted, whole frames
 * only, 0 when the ring is full. Playback starts once describe()'s prebuffer
 * is filled. Playback takes REP_AUDIO_OUT_CHUNK_FRAMES frames at a time; when
 * fewer are buffered silence is played (UNDERRUN; the remainder waits for
 * more data or finish()) and after a while the codec and the amplifier are
 * switched off (PAUSED) until the prebuffer is filled again. Closing the
 * handle (core handle_close) stops the sound at once, without a completion.
 *
 * Volume: volume_percent scales the samples; the system volume and its cap
 * apply on top and cannot be raised by an application.
 *
 * A subscription to REP_AUDIO_OUT_TOPIC_STATE receives
 * REP_AUDIO_OUT_EVENT_STATE whenever the playback phase of this instance's
 * session changes (coalesced: only the latest waits). */
#ifndef REP_REP4_AUDIO_OUT_H
#define REP_REP4_AUDIO_OUT_H

#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Frames played at a time: a smaller remainder waits (see above). */
#define REP_AUDIO_OUT_CHUNK_FRAMES UINT32_C(256)

/* Feature word 0. */
#define REP_AUDIO_OUT_F_PCM16 UINT32_C(0x01)

/* rep_audio_out_info_t.rates */
#define REP_AUDIO_RATE_8000 UINT32_C(0x01)
#define REP_AUDIO_RATE_16000 UINT32_C(0x02)
#define REP_AUDIO_RATE_24000 UINT32_C(0x04)
#define REP_AUDIO_RATE_32000 UINT32_C(0x08)
#define REP_AUDIO_RATE_48000 UINT32_C(0x10)

typedef struct {
    uint32_t struct_size;
    uint32_t rates;        /* REP_AUDIO_RATE_* accepted by open() */
    uint16_t channels_max; /* 1 or 2 */
    uint16_t prebuffer_ms; /* buffered before playback starts or resumes */
    uint32_t buffer_bytes; /* the ring: the most write() accepts at once */
    uint32_t reserved;
} rep_audio_out_info_t;

/* Playback phase (rep_audio_out_state_t.phase, the state event). */
#define REP_AUDIO_OUT_WAITING UINT16_C(1)  /* filling the prebuffer, speaker off */
#define REP_AUDIO_OUT_PLAYING UINT16_C(2)
#define REP_AUDIO_OUT_UNDERRUN UINT16_C(3) /* under a chunk buffered: silence is played */
#define REP_AUDIO_OUT_PAUSED UINT16_C(4)   /* the underrun lasted: speaker off */
#define REP_AUDIO_OUT_DRAINING UINT16_C(5) /* after finish(): the rest plays out */

typedef struct {
    uint32_t struct_size;
    uint16_t phase;          /* REP_AUDIO_OUT_* */
    uint16_t reserved0;
    uint32_t buffered_bytes; /* waiting in the ring */
    uint32_t writable_bytes; /* what write() would accept now */
    uint32_t underruns;      /* PLAYING to UNDERRUN transitions of this session */
    uint32_t reserved;
} rep_audio_out_state_t;

/* rep_audio_out_end_t.reason */
#define REP_AUDIO_OUT_END_DRAINED UINT16_C(1)   /* finish() played everything; result REP_OK */
#define REP_AUDIO_OUT_END_SUSPENDED UINT16_C(2) /* the application was suspended */
#define REP_AUDIO_OUT_END_STOPPED UINT16_C(3)   /* the application is stopping */
#define REP_AUDIO_OUT_END_PREEMPTED UINT16_C(4) /* a system sound with priority took the speaker */
#define REP_AUDIO_OUT_END_FAILED UINT16_C(5)    /* the codec failed; result REP_ERR_IO */

/* Payload of the session's REP_EVENT_COMPLETED (payload_length 8). The
 * result is REP_OK for DRAINED, REP_ERR_IO for FAILED and
 * REP_ERR_UNAVAILABLE otherwise. */
typedef struct {
    uint16_t reason;     /* REP_AUDIO_OUT_END_* */
    uint16_t reserved;
    uint32_t underruns;  /* of the whole session */
} rep_audio_out_end_t;

#define REP_AUDIO_OUT_TOPIC_STATE UINT32_C(1)
#define REP_AUDIO_OUT_EVENT_STATE UINT16_C(0x0100)

/* Payload of REP_AUDIO_OUT_EVENT_STATE (payload_length 8); the event's
 * revision increases with every change. */
typedef struct {
    uint16_t phase;     /* REP_AUDIO_OUT_* */
    uint16_t reserved;
    uint32_t underruns;
} rep_audio_out_state_event_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_AUDIO_OUT, major 1 */
    int32_t (*describe)(uint32_t instance, rep_audio_out_info_t *out);
    /* REP_ERR_INVALID for a rate not in describe(), channels other than 1
     * or 2, volume_percent above 100; REP_ERR_BUSY while the speaker is in
     * use (another session or a system sound); REP_ERR_UNAVAILABLE when the
     * output failed at start. */
    int32_t (*open)(uint32_t instance, uint32_t sample_rate, uint32_t channels, uint32_t volume_percent,
                    rep_handle_t *out);
    /* Copies whole frames from pcm and returns the bytes accepted (0..bytes).
     * REP_ERR_STALE for a closed or foreign handle, REP_ERR_UNAVAILABLE after
     * the session ended, REP_ERR_INVALID after finish(). */
    int32_t (*write)(uint32_t instance, rep_handle_t session, const void *pcm, uint32_t bytes);
    int32_t (*state)(uint32_t instance, rep_handle_t session, rep_audio_out_state_t *out);
    /* Plays out what is buffered, then completes with DRAINED. Writes are
     * refused afterwards. */
    int32_t (*finish)(uint32_t instance, rep_handle_t session);
    /* Subscribes to `topic` (REP_AUDIO_OUT_TOPIC_STATE); flags must be 0. */
    int32_t (*subscribe)(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out);
} rep_audio_out_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_audio_out_info_t) == 20, "audio out info");
REP_STATIC_ASSERT(sizeof(rep_audio_out_state_t) == 24, "audio out state");
REP_STATIC_ASSERT(sizeof(rep_audio_out_end_t) == 8, "audio out end");
REP_STATIC_ASSERT(sizeof(rep_audio_out_state_event_t) == 8, "audio out state event");
REP_STATIC_ASSERT(sizeof(rep_audio_out_service_v1_t) == 16 + 6 * sizeof(void *), "audio out v1 table");

#ifdef __cplusplus
}
#endif
#endif
