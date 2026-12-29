/* ABI 4 audio_in service v1 (docs/device-services.md sections 12.7, 12.8).
 *
 * A session is an operation (section 8.2.1) around the system's one capture
 * session (roundie_audio). The capture task asks whether the handle is still
 * open, reports every chunk and the end; this file turns those into the
 * level event and the completion. Nothing here reaches the codec.
 *
 * Locks: input_lock is a spinlock (a critical section), so neither a
 * roundie_audio call (they wait on a mutex) nor a call that wakes the
 * executor (op_finish, sub_post: a semaphore give) is made under it. The
 * capture task calls back with no audio lock held. */
#include <string.h>
#include "audio_in4_state.h"
#include "manager_private.h"
#include "roundie_elf_audio.h"
#if CONFIG_ROUNDIE_AUDIO
#include "rep4_struct.h"
#include "roundie_audio.h"

#define LEVEL_TOPIC REP_AUDIO_IN_TOPIC_LEVEL

/* audio_in4_state.c maps these values. */
_Static_assert(ROUNDIE_AUDIO_END_CLOSED == 2 && ROUNDIE_AUDIO_END_FAILED == 4, "capture end reasons");
_Static_assert(REP4_AUDIO_IN_END_SERVICE > ROUNDIE_AUDIO_END_FAILED, "service end reasons");
_Static_assert(REP_AUDIO_IN_CHUNK_FRAMES == ROUNDIE_AUDIO_CHUNK_FRAMES, "capture chunk");

typedef struct {
    uint32_t serial; /* the client context; 0: no session */
    uint32_t instance;
    uint32_t token;  /* the operation; 0 until submitted */
    roundie_audio_capture_t capture;
} session_t;

static roundie_lock_t input_lock = ROUNDIE_LOCK_INITIALIZER;
static session_t session;
static uint32_t serial_counter;
static uint32_t level_revision;
/* A session that ended while open() was still submitting its operation:
 * open() delivers this end as the completion of the handle it returns. */
static struct {
    uint32_t serial;
    rep4_audio_in_end_t end;
} early_end;
static rep_audio_in_info_t info;

static bool client_alive(uint32_t context);
static void client_chunk(uint32_t context, const roundie_audio_capture_info_t *chunk);
static void client_ended(uint32_t context, uint32_t reason, uint32_t overruns, uint32_t frames);

static const roundie_audio_capture_client_t client = {client_alive, client_chunk, client_ended};

static void audio_in4_end(uint16_t reason);

static void audio_in4_stopped(void)
{
    audio_in4_end(REP_AUDIO_IN_END_STOPPED);
}

static void audio_in4_suspended(void)
{
    audio_in4_end(REP_AUDIO_IN_END_SUSPENDED);
}

static const roundie_elf_service_ops_t audio_in4_ops = {audio_in4_stopped, audio_in4_suspended, NULL, NULL, NULL};

void roundie_elf_audio_in4_configure(void)
{
    roundie_audio_status_t status;
    roundie_audio_status(&status);
    if (!status.capture_ready || status.microphones == 0) {
        return; /* ABSENT */
    }
    rep_audio_in_info_t configured;
    memset(&configured, 0, sizeof(configured));
    configured.struct_size = sizeof(configured);
    configured.rates = REP_AUDIO_RATE_8000 | REP_AUDIO_RATE_16000 | REP_AUDIO_RATE_24000 | REP_AUDIO_RATE_32000 |
                       REP_AUDIO_RATE_48000;
    configured.channels_max = status.microphones >= 2U ? 2U : 1U;
    configured.microphones = status.microphones;
    configured.buffer_bytes = ROUNDIE_AUDIO_CAPTURE_RING_BYTES;
    configured.warmup_ms = ROUNDIE_AUDIO_CAPTURE_WARMUP_MS;
    configured.chunk_frames = REP_AUDIO_IN_CHUNK_FRAMES;
    if (roundie_elf_service_add_permitted(REP_SVC_AUDIO_IN, 0, REP_AUDIO_IN_F_PCM16 | REP_AUDIO_IN_F_DUPLEX,
                                          REP_PERMISSION_MIC, &roundie_elf_audio_in4_table, &audio_in4_ops)) {
        info = configured;
    }
}

static void progress_from(const roundie_audio_capture_info_t *capture, rep4_audio_in_progress_t *out)
{
    memset(out, 0, sizeof(*out));
    out->buffered = capture->buffered;
    out->overruns = capture->overruns;
    out->frames = capture->frames;
    out->peak[0] = capture->peak[0];
    out->peak[1] = capture->peak[1];
    out->running = capture->running;
}

/* Capture task: false once the application closed the handle or stopped. */
static bool client_alive(uint32_t context)
{
    roundie_lock(&input_lock);
    bool mine = session.serial == context;
    uint32_t token = session.token;
    roundie_unlock(&input_lock);
    if (!mine) {
        return false;
    }
    return token == 0 || roundie_elf_op_running(token); /* 0: open() is still submitting */
}

/* Capture task, after every stored or dropped chunk. */
static void client_chunk(uint32_t context, const roundie_audio_capture_info_t *chunk)
{
    if (roundie_elf_sub_count(REP_SVC_AUDIO_IN, LEVEL_TOPIC) == 0) {
        return; /* nobody listens: no wake of the executor */
    }
    roundie_lock(&input_lock);
    bool current = session.serial == context;
    uint32_t revision = 0;
    if (current) {
        level_revision++;
        revision = level_revision;
    }
    roundie_unlock(&input_lock);
    if (current) {
        rep4_audio_in_progress_t progress;
        progress_from(chunk, &progress);
        rep_event_v4_t event;
        rep4_audio_in_level_event(&progress, revision, (uint64_t)roundie_time_us(), &event);
        roundie_elf_sub_post(REP_SVC_AUDIO_IN, LEVEL_TOPIC, &event);
    }
}

/* Capture task, exactly once per session. */
static void client_ended(uint32_t context, uint32_t reason, uint32_t overruns, uint32_t frames)
{
    rep4_audio_in_end_t end;
    rep4_audio_in_end(reason, overruns, frames, &end);
    roundie_lock(&input_lock);
    uint32_t token = 0;
    if (session.serial == context) {
        token = session.token;
        if (token == 0) {
            early_end.serial = context;
            early_end.end = end;
        }
        memset(&session, 0, sizeof(session));
    }
    roundie_unlock(&input_lock);
    if (token != 0) {
        /* Also frees the slot of a handle the application closed. */
        (void)roundie_elf_op_finish(token, end.result, 0, &end.end, sizeof(end.end));
    }
}

/* Executor, outside the runtime lock: as audio4_end. */
static void audio_in4_end(uint16_t reason)
{
    roundie_lock(&input_lock);
    roundie_audio_capture_t capture = session.capture;
    roundie_unlock(&input_lock);
    if (capture != 0) {
        roundie_audio_capture_end(capture, REP4_AUDIO_IN_END_SERVICE | reason);
    }
}

void roundie_elf_audio_in4_set_allowed(bool allowed)
{
    if (!allowed) {
        /* This service's session first, so it ends with its reason; then the
         * path is closed for every system client. */
        audio_in4_end(REP_AUDIO_IN_END_REVOKED);
    }
    roundie_audio_capture_set_allowed(allowed);
}

static int32_t input_describe(uint32_t instance, rep_audio_in_info_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    int32_t written = rep4_struct_write(out, sizeof(info), &info, sizeof(info));
    return written < 0 ? written : REP_OK;
}

static int32_t input_open(uint32_t instance, uint32_t sample_rate, uint32_t channels, uint32_t flags,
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
    result = rep4_audio_in_check(info.rates, info.channels_max, sample_rate, channels, flags);
    if (result != REP_OK) {
        return result;
    }
    roundie_lock(&input_lock);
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
    roundie_unlock(&input_lock);
    if (held) {
        return REP_ERR_BUSY;
    }
    roundie_audio_capture_t capture = 0;
    esp_err_t opened = roundie_audio_capture_open(instance, sample_rate, (uint8_t)channels, &client, serial,
                                                  &capture);
    if (opened != ESP_OK) {
        roundie_lock(&input_lock);
        memset(&session, 0, sizeof(session));
        roundie_unlock(&input_lock);
        /* INVALID_STATE: another capture, or the speaker at another rate. */
        /* NOT_ALLOWED: the user's microphone switch is off. */
        return opened == ESP_ERR_INVALID_STATE ? REP_ERR_BUSY
               : opened == ESP_ERR_NOT_ALLOWED ? REP_ERR_DENIED
                                                : REP_ERR_UNAVAILABLE;
    }
    rep_handle_t handle = 0;
    uint32_t token = 0;
    result = roundie_elf_op_submit(instance, REP_SVC_AUDIO_IN, &handle, &token);
    if (result == REP_OK) {
        /* A session runs until it ends: begun at once, finished by the capture task. */
        bool detached = false;
        result = roundie_elf_op_begin(token, &detached);
        if (result != REP_OK) {
            (void)roundie_elf_op_finish(token, REP_ERR_CANCELLED, 0, NULL, 0);
            handle = 0;
            token = 0;
        }
    }
    roundie_lock(&input_lock);
    bool ended = session.serial != serial; /* failed meanwhile */
    bool ended_early = ended && early_end.serial == serial;
    rep4_audio_in_end_t end = early_end.end;
    if (!ended) {
        session.token = token;
        session.capture = capture;
    }
    early_end.serial = 0;
    roundie_unlock(&input_lock);
    if (ended_early && token != 0) {
        /* The handle is returned and its completion says why it ended. */
        (void)roundie_elf_op_finish(token, end.result, 0, &end.end, sizeof(end.end));
    }
    if (result != REP_OK) {
        /* Without an operation the capture is ended; client_ended clears the session. */
        roundie_audio_capture_end(capture, ROUNDIE_AUDIO_END_CLOSED);
        return result;
    }
    *out = handle;
    return REP_OK;
}

/* The capture of the instance's session `handle`. */
static int32_t session_capture(uint32_t instance, rep_handle_t handle, roundie_audio_capture_t *capture)
{
    uint32_t token = 0;
    bool finished = false;
    int32_t result = roundie_elf_op_find(instance, REP_SVC_AUDIO_IN, handle, &token, &finished);
    if (result != REP_OK) {
        return result;
    }
    if (finished) {
        return REP_ERR_UNAVAILABLE;
    }
    roundie_lock(&input_lock);
    bool current = session.serial != 0 && session.token == token;
    *capture = current ? session.capture : 0;
    roundie_unlock(&input_lock);
    return current ? REP_OK : REP_ERR_UNAVAILABLE;
}

static int32_t input_read(uint32_t instance, rep_handle_t handle, void *buffer, uint32_t capacity)
{
    roundie_audio_capture_t capture = 0;
    int32_t result = session_capture(instance, handle, &capture);
    if (result != REP_OK) {
        return result;
    }
    if (capacity == 0) {
        return 0;
    }
    if (capacity > INT32_MAX || !roundie_elf_app_range(instance, buffer, capacity, true)) {
        return REP_ERR_INVALID;
    }
    int32_t copied = roundie_audio_capture_read(capture, buffer, capacity);
    return copied < 0 ? REP_ERR_UNAVAILABLE : copied;
}

static int32_t input_state(uint32_t instance, rep_handle_t handle, rep_audio_in_state_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    rep4_audio_in_progress_t progress;
    memset(&progress, 0, sizeof(progress));
    roundie_audio_capture_t capture = 0;
    int32_t result = session_capture(instance, handle, &capture);
    roundie_audio_capture_info_t current;
    if (result == REP_OK && !roundie_audio_capture_info(capture, &current)) {
        result = REP_ERR_UNAVAILABLE;
    }
    if (result == REP_OK) {
        progress_from(&current, &progress);
    }
    rep_audio_in_state_t state;
    rep4_audio_in_state(&progress, &state);
    if (result != REP_OK) {
        state.phase = 0;
    }
    int32_t written = rep4_struct_write(out, sizeof(state), &state, sizeof(state));
    if (written < 0) {
        return written;
    }
    return result;
}

static int32_t input_subscribe(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    if (topic != LEVEL_TOPIC || flags != 0) {
        return REP_ERR_INVALID;
    }
    rep_handle_t handle = 0;
    int32_t result = roundie_elf_sub_open(instance, REP_SVC_AUDIO_IN, (uint16_t)topic, &handle);
    *out = handle;
    return result;
}

const rep_audio_in_service_v1_t roundie_elf_audio_in4_table = {
    {REP_SVC_AUDIO_IN, 1, 0, sizeof(rep_audio_in_service_v1_t), 0},
    input_describe,
    input_open,
    input_read,
    input_state,
    input_subscribe,
};
#else
void roundie_elf_audio_in4_configure(void)
{
}
#endif
