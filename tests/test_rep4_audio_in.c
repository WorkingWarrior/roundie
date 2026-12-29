/* ABI 4 audio_in service, pure parts (components/roundie_elf/audio_in4_state.c):
 * arguments, end-reason mapping, state and the level event. The session
 * through the manager is in test_elf.c (mode 11). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/audio_in4_state.h"

static void test_check(void)
{
    uint32_t all = 0x1FU;
    assert(rep4_audio_in_check(all, 2, 8000, 1, 0) == REP_OK);
    assert(rep4_audio_in_check(all, 2, 16000, 2, 0) == REP_OK);
    assert(rep4_audio_in_check(all, 2, 24000, 1, 0) == REP_OK);
    assert(rep4_audio_in_check(all, 2, 32000, 1, 0) == REP_OK);
    assert(rep4_audio_in_check(all, 2, 48000, 2, 0) == REP_OK);
    assert(rep4_audio_in_check(all, 2, 44100, 1, 0) == REP_ERR_INVALID);
    assert(rep4_audio_in_check(all, 2, 0, 1, 0) == REP_ERR_INVALID);
    assert(rep4_audio_in_check(all, 2, 16000, 0, 0) == REP_ERR_INVALID);
    assert(rep4_audio_in_check(all, 2, 16000, 3, 0) == REP_ERR_INVALID);
    /* No flags are defined in minor 0. */
    assert(rep4_audio_in_check(all, 2, 16000, 1, 1) == REP_ERR_INVALID);
    assert(rep4_audio_in_check(all, 2, 16000, 1, 0x80000000U) == REP_ERR_INVALID);
    /* A rate or a channel count the device does not offer. */
    assert(rep4_audio_in_check(REP_AUDIO_RATE_16000, 2, 8000, 1, 0) == REP_ERR_INVALID);
    assert(rep4_audio_in_check(REP_AUDIO_RATE_16000, 2, 16000, 1, 0) == REP_OK);
    assert(rep4_audio_in_check(all, 1, 16000, 2, 0) == REP_ERR_INVALID);
    assert(rep4_audio_in_check(all, 1, 16000, 1, 0) == REP_OK);
}

static void test_end(void)
{
    rep4_audio_in_end_t end;
    memset(&end, 0xA5, sizeof(end));
    rep4_audio_in_end(REP4_AUDIO_IN_END_SERVICE | REP_AUDIO_IN_END_SUSPENDED, 3, 4096, &end);
    assert(end.result == REP_ERR_UNAVAILABLE && end.end.reason == REP_AUDIO_IN_END_SUSPENDED);
    assert(end.end.overruns == 3 && end.end.frames == 4096 && end.end.reserved == 0);
    rep4_audio_in_end(REP4_AUDIO_IN_END_SERVICE | REP_AUDIO_IN_END_STOPPED, 0, 0, &end);
    assert(end.result == REP_ERR_UNAVAILABLE && end.end.reason == REP_AUDIO_IN_END_STOPPED);
    rep4_audio_in_end(REP4_AUDIO_IN_END_SERVICE | REP_AUDIO_IN_END_PREEMPTED, 0, 0, &end);
    assert(end.result == REP_ERR_UNAVAILABLE && end.end.reason == REP_AUDIO_IN_END_PREEMPTED);
    /* The microphone permission was withdrawn. */
    rep4_audio_in_end(REP4_AUDIO_IN_END_SERVICE | REP_AUDIO_IN_END_REVOKED, 0, 0, &end);
    assert(end.result == REP_ERR_DENIED && end.end.reason == REP_AUDIO_IN_END_REVOKED);
    /* The system's FAILED (roundie_audio.h: 4). */
    rep4_audio_in_end(4, 1, 2, &end);
    assert(end.result == REP_ERR_IO && end.end.reason == REP_AUDIO_IN_END_FAILED);
    assert(end.end.overruns == 1 && end.end.frames == 2);
    /* Closed by the application (or anything else): no completion reason. */
    rep4_audio_in_end(1, 0, 0, &end);
    assert(end.result == REP_ERR_CANCELLED && end.end.reason == 0);
    rep4_audio_in_end(0, 0, 0, &end);
    assert(end.result == REP_ERR_CANCELLED && end.end.reason == 0);
}

static void test_state_and_event(void)
{
    rep4_audio_in_progress_t progress = {
        .buffered = 1024, .overruns = 2, .frames = 777, .peak = {1200, 34}, .running = false};
    rep_audio_in_state_t state;
    memset(&state, 0xA5, sizeof(state));
    rep4_audio_in_state(&progress, &state);
    assert(state.struct_size == sizeof(state) && state.phase == REP_AUDIO_IN_STARTING && state.reserved0 == 0);
    assert(state.buffered_bytes == 1024 && state.overruns == 2 && state.frames == 777);
    assert(state.peak[0] == 1200 && state.peak[1] == 34);
    progress.running = true;
    rep4_audio_in_state(&progress, &state);
    assert(state.phase == REP_AUDIO_IN_RECORDING);

    rep_event_v4_t event;
    memset(&event, 0xA5, sizeof(event));
    rep4_audio_in_level_event(&progress, 9, 123456789ULL, &event);
    assert(event.service == REP_SVC_AUDIO_IN && event.kind == REP_AUDIO_IN_EVENT_LEVEL);
    assert(event.revision == 9 && event.monotonic_us == 123456789ULL && event.flags == 0 && event.handle == 0);
    assert(event.payload_length == sizeof(rep_audio_in_level_event_t));
    rep_audio_in_level_event_t payload;
    memcpy(&payload, event.data, sizeof(payload));
    assert(payload.peak[0] == 1200 && payload.peak[1] == 34 && payload.buffered_bytes == 1024);
    assert(payload.overruns == 2 && payload.frames == 777);
    for (uint32_t i = sizeof(payload); i < sizeof(event.data); i++) {
        assert(event.data[i] == 0);
    }
}

int main(void)
{
    test_check();
    test_end();
    test_state_and_event();
    puts("ABI4 audio_in units: arguments, end reasons, state, level event PASS");
    return 0;
}
