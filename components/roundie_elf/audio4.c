/* ABI 4 audio_out service v1 (docs/device-services.md sections 12.6, 12.7).
 *
 * A session is an operation (section 8.2.1) around the system's one PCM
 * stream (roundie_audio). The audio task reports phase changes, asks whether
 * the handle is still open and reports the end; this file turns those into
 * the state event and the completion. Nothing here reaches the codec.
 *
 * Locks: audio_lock is a spinlock (a critical section), so neither a
 * roundie_audio call (they wait on a mutex) nor a call that wakes the
 * executor (op_finish, sub_post: a semaphore give) is made under it. The
 * audio task calls back with no audio lock held. */
#include <string.h>
#include "audio4_state.h"
#include "manager_private.h"
#include "roundie_elf_audio.h"
#if CONFIG_ROUNDIE_AUDIO
#include "rep4_struct.h"
#include "roundie_audio.h"

#define STATE_TOPIC REP_AUDIO_OUT_TOPIC_STATE

/* audio4_state.c maps these values. */
_Static_assert(ROUNDIE_AUDIO_END_DRAINED == 1 && ROUNDIE_AUDIO_END_CLOSED == 2, "audio end reasons");
_Static_assert(ROUNDIE_AUDIO_END_PREEMPTED == 3 && ROUNDIE_AUDIO_END_FAILED == 4, "audio end reasons");
_Static_assert(REP4_AUDIO_END_SERVICE > ROUNDIE_AUDIO_END_FAILED, "service end reasons");
_Static_assert(REP_AUDIO_OUT_CHUNK_FRAMES == ROUNDIE_AUDIO_CHUNK_FRAMES, "playback chunk");

typedef struct {
    uint32_t serial;  /* the client context; 0: no session */
    uint32_t instance;
    uint32_t token;   /* the operation; 0 until submitted */
    roundie_audio_stream_t stream;
    bool finishing;
} session_t;

static roundie_lock_t audio_lock = ROUNDIE_LOCK_INITIALIZER;
static session_t session;
static uint32_t serial_counter;
static uint32_t state_revision;
/* A session that ended while open() was still submitting its operation:
 * open() delivers this end as the completion of the handle it returns. */
static struct {
    uint32_t serial;
    rep4_audio_out_end_t end;
} early_end;
static rep_audio_out_info_t info;

static void client_phase(uint32_t context, uint8_t phase, uint32_t underruns);
static bool client_alive(uint32_t context);
static void client_ended(uint32_t context, uint32_t reason, uint32_t underruns);

static const roundie_audio_client_t client = {client_phase, client_alive, client_ended};

static void audio4_end(uint16_t reason);

static void audio4_stopped(void)
{
    audio4_end(REP_AUDIO_OUT_END_STOPPED);
}

static void audio4_suspended(void)
{
    audio4_end(REP_AUDIO_OUT_END_SUSPENDED);
}

static const roundie_elf_service_ops_t audio4_ops = {audio4_stopped, audio4_suspended, NULL, NULL, NULL};

void roundie_elf_audio4_configure(void)
{
    rep_audio_out_info_t configured;
    memset(&configured, 0, sizeof(configured));
    configured.struct_size = sizeof(configured);
    configured.rates = REP4_AUDIO_OUT_RATES;
    configured.channels_max = 2;
    configured.prebuffer_ms = ROUNDIE_AUDIO_PREBUFFER_MS;
    configured.buffer_bytes = ROUNDIE_AUDIO_RING_BYTES;
    configured.chunk_frames = REP_AUDIO_OUT_CHUNK_FRAMES;
    if (roundie_elf_service_add(REP_SVC_AUDIO_OUT, 0, REP_AUDIO_OUT_F_PCM16, &roundie_elf_audio4_table, &audio4_ops)) {
        info = configured;
    }
}

/* Audio task. */
static void client_phase(uint32_t context, uint8_t phase, uint32_t underruns)
{
    roundie_lock(&audio_lock);
    bool current = session.serial == context;
    bool finishing = session.finishing;
    uint32_t revision = 0;
    if (current) {
        state_revision++;
        revision = state_revision;
    }
    roundie_unlock(&audio_lock);
    if (current) {
        rep_event_v4_t event;
        rep4_audio_out_state_event(rep4_audio_out_phase(phase, finishing), underruns, revision,
                                   (uint64_t)roundie_time_us(), &event);
        roundie_elf_sub_post(REP_SVC_AUDIO_OUT, STATE_TOPIC, &event);
    }
}

/* Audio task: false once the application closed the handle or stopped. */
static bool client_alive(uint32_t context)
{
    roundie_lock(&audio_lock);
    bool mine = session.serial == context;
    uint32_t token = session.token;
    roundie_unlock(&audio_lock);
    if (!mine) {
        return false;
    }
    return token == 0 || roundie_elf_op_running(token); /* 0: open() is still submitting */
}

/* Audio task, exactly once per stream. */
static void client_ended(uint32_t context, uint32_t reason, uint32_t underruns)
{
    rep4_audio_out_end_t end;
    rep4_audio_out_end(reason, underruns, &end);
    roundie_lock(&audio_lock);
    uint32_t token = 0;
    if (session.serial == context) {
        token = session.token;
        if (token == 0) {
            early_end.serial = context;
            early_end.end = end;
        }
        memset(&session, 0, sizeof(session));
    }
    roundie_unlock(&audio_lock);
    if (token != 0) {
        /* Also frees the slot of a handle the application closed. */
        (void)roundie_elf_op_finish(token, end.result, 0, &end.end, sizeof(end.end));
    }
}

/* Executor, outside the runtime lock: the instance's session ends; does not
 * wait. */
static void audio4_end(uint16_t reason)
{
    roundie_lock(&audio_lock);
    roundie_audio_stream_t stream = session.stream;
    roundie_unlock(&audio_lock);
    if (stream != 0) {
        roundie_audio_stream_end(stream, REP4_AUDIO_END_SERVICE | reason);
    }
}

static int32_t audio_describe(uint32_t instance, rep_audio_out_info_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    int32_t written = rep4_struct_write(out, sizeof(info), &info, sizeof(info));
    return written < 0 ? written : REP_OK;
}

static int32_t audio_open(uint32_t instance, uint32_t sample_rate, uint32_t channels, uint32_t volume_percent,
                          rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    result = rep4_audio_out_check(info.rates, sample_rate, channels, volume_percent);
    if (result != REP_OK) {
        return result;
    }
    roundie_lock(&audio_lock);
    bool held = session.serial != 0;
    uint32_t serial = 0;
    if (!held) {
        serial_counter++;
        if (serial_counter == 0) {
            serial_counter++;
        }
        serial = serial_counter;
        session.serial = serial; /* reserved: a second open is BUSY */
        session.instance = instance;
    }
    roundie_unlock(&audio_lock);
    if (held) {
        return REP_ERR_BUSY;
    }
    roundie_audio_stream_t stream = roundie_audio_stream_open_client(instance, sample_rate, (uint8_t)channels,
                                                                     (uint8_t)volume_percent, &client, serial);
    if (stream == 0) {
        roundie_lock(&audio_lock);
        memset(&session, 0, sizeof(session));
        roundie_unlock(&audio_lock);
        /* A tone, a melody or an ABI 3 stream holds the speaker, or the
         * microphones record at another rate (one I2S clock). */
        if (roundie_audio_busy() || roundie_audio_rate_conflict(false, sample_rate)) {
            return REP_ERR_BUSY;
        }
        return REP_ERR_UNAVAILABLE;
    }
    rep_handle_t handle = 0;
    uint32_t token = 0;
    result = roundie_elf_op_submit(instance, REP_SVC_AUDIO_OUT, &handle, &token);
    if (result == REP_OK) {
        /* A session runs until it ends: begun at once, finished by the audio task. */
        bool detached = false;
        result = roundie_elf_op_begin(token, &detached);
        if (result != REP_OK) {
            (void)roundie_elf_op_finish(token, REP_ERR_CANCELLED, 0, NULL, 0);
            handle = 0;
            token = 0;
        }
    }
    roundie_lock(&audio_lock);
    bool ended = session.serial != serial; /* preempted or failed meanwhile */
    bool ended_early = ended && early_end.serial == serial;
    rep4_audio_out_end_t end = early_end.end;
    if (!ended) {
        session.token = token;
        session.stream = stream;
    }
    early_end.serial = 0;
    roundie_unlock(&audio_lock);
    if (ended_early && token != 0) {
        /* The handle is returned and its completion says why it ended. */
        (void)roundie_elf_op_finish(token, end.result, 0, &end.end, sizeof(end.end));
    }
    if (result != REP_OK) {
        /* Without an operation the stream is ended; client_ended clears the session. */
        roundie_audio_stream_end(stream, ROUNDIE_AUDIO_END_CLOSED);
        return result;
    }
    *out = handle;
    return REP_OK;
}

/* The stream of the instance's session `handle`. */
static int32_t session_stream(uint32_t instance, rep_handle_t handle, roundie_audio_stream_t *stream,
                              bool *finishing)
{
    uint32_t token = 0;
    bool finished = false;
    int32_t result = roundie_elf_op_find(instance, REP_SVC_AUDIO_OUT, handle, &token, &finished);
    if (result != REP_OK) {
        return result;
    }
    if (finished) {
        return REP_ERR_UNAVAILABLE;
    }
    roundie_lock(&audio_lock);
    bool current = session.serial != 0 && session.token == token;
    *stream = current ? session.stream : 0;
    *finishing = current && session.finishing;
    roundie_unlock(&audio_lock);
    return current ? REP_OK : REP_ERR_UNAVAILABLE;
}

static int32_t audio_write(uint32_t instance, rep_handle_t handle, const void *pcm, uint32_t bytes)
{
    roundie_audio_stream_t stream = 0;
    bool finishing = false;
    int32_t result = session_stream(instance, handle, &stream, &finishing);
    if (result != REP_OK) {
        return result;
    }
    if (finishing) {
        return REP_ERR_INVALID;
    }
    if (bytes == 0) {
        return 0;
    }
    if (bytes > INT32_MAX || !roundie_elf_app_range(instance, pcm, bytes, false)) {
        return REP_ERR_INVALID;
    }
    int32_t accepted = roundie_audio_stream_write(stream, pcm, bytes);
    return accepted < 0 ? REP_ERR_UNAVAILABLE : accepted;
}

static int32_t audio_state(uint32_t instance, rep_handle_t handle, rep_audio_out_state_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    rep_audio_out_state_t state;
    memset(&state, 0, sizeof(state));
    state.struct_size = sizeof(state);
    roundie_audio_stream_t stream = 0;
    bool finishing = false;
    int32_t result = session_stream(instance, handle, &stream, &finishing);
    roundie_audio_stream_info_t current;
    if (result == REP_OK && !roundie_audio_stream_info(stream, &current)) {
        result = REP_ERR_UNAVAILABLE;
    }
    if (result == REP_OK) {
        state.phase = rep4_audio_out_phase(current.phase, finishing);
        state.buffered_bytes = current.buffered;
        state.writable_bytes = finishing ? 0 : current.writable;
        state.underruns = current.underruns;
    }
    int32_t written = rep4_struct_write(out, sizeof(state), &state, sizeof(state));
    if (written < 0) {
        return written;
    }
    return result;
}

static int32_t audio_finish(uint32_t instance, rep_handle_t handle)
{
    roundie_audio_stream_t stream = 0;
    bool finishing = false;
    int32_t result = session_stream(instance, handle, &stream, &finishing);
    if (result != REP_OK || finishing) {
        return result;
    }
    roundie_lock(&audio_lock);
    if (session.stream == stream) {
        session.finishing = true;
    }
    roundie_unlock(&audio_lock);
    roundie_audio_stream_close(stream, true);
    return REP_OK;
}

static int32_t audio_subscribe(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    if (topic != STATE_TOPIC || flags != 0) {
        return REP_ERR_INVALID;
    }
    rep_handle_t handle = 0;
    int32_t result = roundie_elf_sub_open(instance, REP_SVC_AUDIO_OUT, (uint16_t)topic, &handle);
    *out = handle;
    return result;
}

const rep_audio_out_service_v1_t roundie_elf_audio4_table = {
    {REP_SVC_AUDIO_OUT, 1, 0, sizeof(rep_audio_out_service_v1_t), 0},
    audio_describe,
    audio_open,
    audio_write,
    audio_state,
    audio_finish,
    audio_subscribe,
};
#else
void roundie_elf_audio4_configure(void)
{
}
#endif
