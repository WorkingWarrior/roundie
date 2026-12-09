#pragma once
/* Pure parts of the ABI 4 audio_out service (audio4.c, section 12.6):
 * arguments, the mapping of the system's playback phases and end reasons to
 * the contract, and the state event. No IDF, no locks; host-tested. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_audio_out.h"

/* The rates the system stream accepts (roundie_audio.h). */
#define REP4_AUDIO_OUT_RATES                                                                                  \
    (REP_AUDIO_RATE_8000 | REP_AUDIO_RATE_16000 | REP_AUDIO_RATE_24000 | REP_AUDIO_RATE_32000 |            \
     REP_AUDIO_RATE_48000)

/* REP_AUDIO_RATE_* bit of a sample rate, 0 for any other. */
uint32_t rep4_audio_rate_bit(uint32_t sample_rate);
/* REP_OK or REP_ERR_INVALID. */
int32_t rep4_audio_out_check(uint32_t rates, uint32_t sample_rate, uint32_t channels, uint32_t volume_percent);

/* End reasons given to roundie_audio_stream_end(): the contract's reason
 * with this bit, so they never collide with the system's own (1..4). */
#define REP4_AUDIO_END_SERVICE 0x100U

typedef struct {
    int32_t result; /* the completion's status */
    rep_audio_out_end_t end;
} rep4_audio_out_end_t;

/* A system end reason (ROUNDIE_AUDIO_END_* or REP4_AUDIO_END_SERVICE | reason)
 * to the completion. CLOSED (the application closed the handle) maps to
 * REP_ERR_CANCELLED with reason 0: nobody receives it. */
void rep4_audio_out_end(uint32_t system_reason, uint32_t underruns, rep4_audio_out_end_t *out);
/* A system playback phase (roundie_playback_phase_t) to REP_AUDIO_OUT_*. */
uint16_t rep4_audio_out_phase(uint8_t system_phase, bool finishing);
void rep4_audio_out_state_event(uint16_t phase, uint32_t underruns, uint32_t revision, uint64_t now_us,
                                rep_event_v4_t *event);
