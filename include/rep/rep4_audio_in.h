/* REP ABI 4 audio input service, major 1 (REP_SVC_AUDIO_IN), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 * Requires the MIC permission (core service_get returns REP_ERR_DENIED
 * without it).
 *
 * One session records 16-bit PCM (mono or stereo, interleaved, native byte
 * order) at a sample rate from describe(). The system owns the microphones:
 * one session at a time in the whole device (docs/device-services.md
 * sections 12.7 and 12.8). Channel n is microphone n; mono is microphone 0.
 *
 * open() starts a session; it is an operation (core section 8.2.1) whose
 * completion, REP_EVENT_COMPLETED with a rep_audio_in_end_t payload, says why
 * the system ended it (suspend, stop, a codec failure). Closing the handle
 * (core handle_close) stops the recording at once, without a completion.
 * After open() the microphones warm up for describe()'s warmup_ms (STARTING);
 * those samples are dropped. Then REP_AUDIO_IN_CHUNK_FRAMES frames at a time
 * enter a system ring of buffer_bytes (RECORDING). read() copies whole frames
 * out of the ring and never blocks. A chunk that does not fit into the ring
 * is dropped and counted as an overrun: read at least as fast as the rate.
 *
 * Duplex (REP_AUDIO_IN_F_DUPLEX): an audio_out session can play while a
 * session records, both at the same sample rate (the codecs share their
 * clocks). Opening either direction at another rate while the other one runs
 * returns REP_ERR_BUSY.
 *
 * A subscription to REP_AUDIO_IN_TOPIC_LEVEL receives REP_AUDIO_IN_EVENT_LEVEL
 * after every chunk of this instance's session (coalesced: only the latest
 * waits). */
#ifndef REP_REP4_AUDIO_IN_H
#define REP_REP4_AUDIO_IN_H

#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Informative (D9): this firmware's chunk. Applications read
 * describe().chunk_frames. */
#define REP_AUDIO_IN_CHUNK_FRAMES UINT32_C(256)

/* Feature word 0. */
#define REP_AUDIO_IN_F_PCM16 UINT32_C(0x01)
#define REP_AUDIO_IN_F_DUPLEX UINT32_C(0x02)

typedef struct {
    uint32_t struct_size;
    uint32_t rates;         /* REP_AUDIO_RATE_* (rep4.h) accepted by open() */
    uint16_t channels_max;  /* 1 or 2 */
    uint16_t microphones;   /* populated microphones */
    uint32_t buffer_bytes;  /* the ring */
    uint16_t warmup_ms;     /* dropped after open() at 16 kHz; longer below it */
    uint16_t reserved0;
    uint32_t chunk_frames;  /* frames recorded at a time */
} rep_audio_in_info_t;

/* Recording phase (rep_audio_in_state_t.phase). */
#define REP_AUDIO_IN_STARTING UINT16_C(1)  /* warming up: nothing recorded yet */
#define REP_AUDIO_IN_RECORDING UINT16_C(2)

typedef struct {
    uint32_t struct_size;
    uint16_t phase;          /* REP_AUDIO_IN_* */
    uint16_t reserved0;
    uint32_t buffered_bytes; /* waiting in the ring: what read() returns at most */
    uint32_t overruns;       /* chunks dropped because the ring was full */
    uint32_t frames;         /* recorded (stored or dropped), modulo 2^32 */
    uint16_t peak[2];        /* largest magnitude of the last chunk per channel, 0..32767 */
} rep_audio_in_state_t;

/* rep_audio_in_end_t.reason; 1 is not used (audio_out's DRAINED). */
#define REP_AUDIO_IN_END_SUSPENDED UINT16_C(2) /* the application was suspended */
#define REP_AUDIO_IN_END_STOPPED UINT16_C(3)   /* the application is stopping */
#define REP_AUDIO_IN_END_PREEMPTED UINT16_C(4) /* the system took the microphones */
#define REP_AUDIO_IN_END_FAILED UINT16_C(5)    /* the codec failed; result REP_ERR_IO */
#define REP_AUDIO_IN_END_REVOKED UINT16_C(6)   /* the microphone permission was withdrawn */

/* Payload of the session's REP_EVENT_COMPLETED (payload_length 12). The
 * result is REP_ERR_IO for FAILED, REP_ERR_DENIED for REVOKED and
 * REP_ERR_UNAVAILABLE otherwise. */
typedef struct {
    uint16_t reason;   /* REP_AUDIO_IN_END_* */
    uint16_t reserved;
    uint32_t overruns; /* of the whole session */
    uint32_t frames;   /* of the whole session, modulo 2^32 */
} rep_audio_in_end_t;

#define REP_AUDIO_IN_TOPIC_LEVEL UINT32_C(1)
#define REP_AUDIO_IN_EVENT_LEVEL UINT16_C(0x0100)

/* Payload of REP_AUDIO_IN_EVENT_LEVEL (payload_length 16); the event's
 * revision increases with every chunk. */
typedef struct {
    uint16_t peak[2];        /* of the chunk, as rep_audio_in_state_t.peak */
    uint32_t buffered_bytes;
    uint32_t overruns;
    uint32_t frames;
} rep_audio_in_level_event_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_AUDIO_IN, major 1 */
    int32_t (*describe)(uint32_t instance, rep_audio_in_info_t *out);
    /* REP_ERR_INVALID for a rate not in describe(), channels other than 1 or
     * 2 (or above channels_max), flags other than 0; REP_ERR_BUSY while
     * another session records or audio_out plays at another rate;
     * REP_ERR_UNAVAILABLE when the input could not start. */
    int32_t (*open)(uint32_t instance, uint32_t sample_rate, uint32_t channels, uint32_t flags,
                    rep_handle_t *out);
    /* Copies up to `capacity` bytes of whole frames into `buffer` and returns
     * the bytes copied (0 when nothing is buffered). REP_ERR_STALE for a
     * closed or foreign handle, REP_ERR_UNAVAILABLE after the session ended. */
    int32_t (*read)(uint32_t instance, rep_handle_t session, void *buffer, uint32_t capacity);
    int32_t (*state)(uint32_t instance, rep_handle_t session, rep_audio_in_state_t *out);
    /* Subscribes to `topic` (REP_AUDIO_IN_TOPIC_LEVEL); flags must be 0. */
    int32_t (*subscribe)(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out);
} rep_audio_in_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_audio_in_info_t) == 24, "audio in info");
REP_STATIC_ASSERT(sizeof(rep_audio_in_state_t) == 24, "audio in state");
REP_STATIC_ASSERT(sizeof(rep_audio_in_end_t) == 12, "audio in end");
REP_STATIC_ASSERT(sizeof(rep_audio_in_level_event_t) == 16, "audio in level event");
REP_STATIC_ASSERT(sizeof(rep_audio_in_service_v1_t) == 16 + 5 * sizeof(void *), "audio in v1 table");

#ifdef __cplusplus
}
#endif
#endif
