#include "audio4_state.h"
#include <string.h>
#include "roundie_stream.h"

/* Values of the system's end reasons (roundie_audio.h), kept here so the pure
 * code needs no IDF header; audio4.c asserts they match. */
#define SYSTEM_END_DRAINED 1U
#define SYSTEM_END_CLOSED 2U
#define SYSTEM_END_PREEMPTED 3U
#define SYSTEM_END_FAILED 4U

uint32_t rep4_audio_rate_bit(uint32_t sample_rate)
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

int32_t rep4_audio_out_check(uint32_t rates, uint32_t sample_rate, uint32_t channels, uint32_t volume_percent)
{
    uint32_t bit = rep4_audio_rate_bit(sample_rate);
    if (bit == 0 || (rates & bit) == 0) {
        return REP_ERR_INVALID;
    }
    if (channels != 1U && channels != 2U) {
        return REP_ERR_INVALID;
    }
    if (volume_percent > 100U) {
        return REP_ERR_INVALID;
    }
    return REP_OK;
}

void rep4_audio_out_end(uint32_t system_reason, uint32_t underruns, rep4_audio_out_end_t *out)
{
    memset(out, 0, sizeof(*out));
    out->end.underruns = underruns;
    if ((system_reason & REP4_AUDIO_END_SERVICE) != 0) {
        out->end.reason = (uint16_t)(system_reason & 0xFFU);
        out->result = REP_ERR_UNAVAILABLE;
    } else if (system_reason == SYSTEM_END_DRAINED) {
        out->end.reason = REP_AUDIO_OUT_END_DRAINED;
        out->result = REP_OK;
    } else if (system_reason == SYSTEM_END_PREEMPTED) {
        out->end.reason = REP_AUDIO_OUT_END_PREEMPTED;
        out->result = REP_ERR_UNAVAILABLE;
    } else if (system_reason == SYSTEM_END_FAILED) {
        out->end.reason = REP_AUDIO_OUT_END_FAILED;
        out->result = REP_ERR_IO;
    } else {
        out->end.reason = 0;
        out->result = REP_ERR_CANCELLED;
    }
}

uint16_t rep4_audio_out_phase(uint8_t system_phase, bool finishing)
{
    uint16_t phase;
    switch ((roundie_playback_phase_t)system_phase) {
    case ROUNDIE_PLAYBACK_PLAYING:
        phase = REP_AUDIO_OUT_PLAYING;
        break;
    case ROUNDIE_PLAYBACK_UNDERRUN:
        phase = REP_AUDIO_OUT_UNDERRUN;
        break;
    case ROUNDIE_PLAYBACK_PAUSED:
        phase = REP_AUDIO_OUT_PAUSED;
        break;
    default:
        phase = REP_AUDIO_OUT_WAITING;
        break;
    }
    if (finishing) {
        phase = REP_AUDIO_OUT_DRAINING;
    }
    return phase;
}

void rep4_audio_out_state_event(uint16_t phase, uint32_t underruns, uint32_t revision, uint64_t now_us,
                                rep_event_v4_t *event)
{
    memset(event, 0, sizeof(*event));
    rep_audio_out_state_event_t payload;
    memset(&payload, 0, sizeof(payload));
    payload.phase = phase;
    payload.underruns = underruns;
    event->service = REP_SVC_AUDIO_OUT;
    event->kind = REP_AUDIO_OUT_EVENT_STATE;
    event->revision = revision;
    event->monotonic_us = now_us;
    event->payload_length = sizeof(payload);
    memcpy(event->data, &payload, sizeof(payload));
}
