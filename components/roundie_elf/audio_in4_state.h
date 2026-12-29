#pragma once
/* Pure parts of the ABI 4 audio_in service (audio_in4.c, section 12.8):
 * arguments, the mapping of the system's end reasons to the contract, the
 * state and the level event. No IDF, no locks; host-tested. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_audio_in.h"

/* REP_OK or REP_ERR_INVALID. */
int32_t rep4_audio_in_check(uint32_t rates, uint32_t channels_max, uint32_t sample_rate, uint32_t channels,
                            uint32_t flags);

/* End reasons given to roundie_audio_capture_end(): the contract's reason
 * with this bit, so they never collide with the system's own (1..4). */
#define REP4_AUDIO_IN_END_SERVICE 0x100U

typedef struct {
    int32_t result; /* the completion's status */
    rep_audio_in_end_t end;
} rep4_audio_in_end_t;

/* A system end reason (ROUNDIE_AUDIO_END_* or REP4_AUDIO_IN_END_SERVICE |
 * reason) to the completion. CLOSED (the application closed the handle)
 * maps to REP_ERR_CANCELLED with reason 0: nobody receives it. */
void rep4_audio_in_end(uint32_t system_reason, uint32_t overruns, uint32_t frames, rep4_audio_in_end_t *out);

/* What the capture path reports about a session (roundie_audio_capture_info_t). */
typedef struct {
    uint32_t buffered;
    uint32_t overruns;
    uint32_t frames;
    uint16_t peak[2];
    bool running; /* past the warm-up */
} rep4_audio_in_progress_t;

void rep4_audio_in_state(const rep4_audio_in_progress_t *progress, rep_audio_in_state_t *out);
void rep4_audio_in_level_event(const rep4_audio_in_progress_t *progress, uint32_t revision, uint64_t now_us,
                               rep_event_v4_t *event);
