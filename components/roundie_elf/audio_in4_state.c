#include "audio_in4_state.h"
#include <string.h>

/* Values of the system's end reasons (roundie_audio.h), kept here so the pure
 * code needs no IDF header; audio_in4.c asserts they match. */
#define SYSTEM_END_FAILED 4U

/* The rate bits of the audio services (rep4.h). */
static uint32_t rate_bit(uint32_t sample_rate)
{
    switch (sample_rate) {
    case 8000U:
        return REP_AUDIO_RATE_8000;
    case 16000U:
        return REP_AUDIO_RATE_16000;
    case 24000U:
        return REP_AUDIO_RATE_24000;
    case 32000U:
        return REP_AUDIO_RATE_32000;
    case 48000U:
        return REP_AUDIO_RATE_48000;
    default:
        return 0;
    }
}

int32_t rep4_audio_in_check(uint32_t rates, uint32_t channels_max, uint32_t sample_rate, uint32_t channels,
                            uint32_t flags)
{
    uint32_t bit = rate_bit(sample_rate);
    if (bit == 0 || (rates & bit) == 0) {
        return REP_ERR_INVALID;
    }
    if (channels < 1U || channels > 2U || channels > channels_max) {
        return REP_ERR_INVALID;
    }
    if (flags != 0) {
        return REP_ERR_INVALID;
    }
    return REP_OK;
}

void rep4_audio_in_end(uint32_t system_reason, uint32_t overruns, uint32_t frames, rep4_audio_in_end_t *out)
{
    memset(out, 0, sizeof(*out));
    out->end.overruns = overruns;
    out->end.frames = frames;
    if ((system_reason & REP4_AUDIO_IN_END_SERVICE) != 0) {
        out->end.reason = (uint16_t)(system_reason & 0xFFU);
        out->result = out->end.reason == REP_AUDIO_IN_END_REVOKED ? REP_ERR_DENIED : REP_ERR_UNAVAILABLE;
    } else if (system_reason == SYSTEM_END_FAILED) {
        out->end.reason = REP_AUDIO_IN_END_FAILED;
        out->result = REP_ERR_IO;
    } else {
        out->end.reason = 0;
        out->result = REP_ERR_CANCELLED;
    }
}

void rep4_audio_in_state(const rep4_audio_in_progress_t *progress, rep_audio_in_state_t *out)
{
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->phase = progress->running ? REP_AUDIO_IN_RECORDING : REP_AUDIO_IN_STARTING;
    out->buffered_bytes = progress->buffered;
    out->overruns = progress->overruns;
    out->frames = progress->frames;
    out->peak[0] = progress->peak[0];
    out->peak[1] = progress->peak[1];
}

void rep4_audio_in_level_event(const rep4_audio_in_progress_t *progress, uint32_t revision, uint64_t now_us,
                               rep_event_v4_t *event)
{
    memset(event, 0, sizeof(*event));
    rep_audio_in_level_event_t payload;
    memset(&payload, 0, sizeof(payload));
    payload.peak[0] = progress->peak[0];
    payload.peak[1] = progress->peak[1];
    payload.buffered_bytes = progress->buffered;
    payload.overruns = progress->overruns;
    payload.frames = progress->frames;
    event->service = REP_SVC_AUDIO_IN;
    event->kind = REP_AUDIO_IN_EVENT_LEVEL;
    event->revision = revision;
    event->monotonic_us = now_us;
    event->payload_length = sizeof(payload);
    memcpy(event->data, &payload, sizeof(payload));
}
