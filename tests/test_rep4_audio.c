/* ABI 4 audio_out service, pure parts (components/roundie_elf/audio4_state.c):
 * arguments, phase and end-reason mapping, the state event. The session
 * through the manager is in test_elf.c (mode 10). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/audio4_state.h"
#include "roundie_stream.h"

static void test_rates(void)
{
    assert(rep4_audio_rate_bit(8000) == REP_AUDIO_RATE_8000);
    assert(rep4_audio_rate_bit(16000) == REP_AUDIO_RATE_16000);
    assert(rep4_audio_rate_bit(24000) == REP_AUDIO_RATE_24000);
    assert(rep4_audio_rate_bit(32000) == REP_AUDIO_RATE_32000);
    assert(rep4_audio_rate_bit(48000) == REP_AUDIO_RATE_48000);
    assert(rep4_audio_rate_bit(0) == 0 && rep4_audio_rate_bit(44100) == 0 && rep4_audio_rate_bit(16001) == 0);
    assert(REP4_AUDIO_OUT_RATES == 0x1FU);
}

static void test_check(void)
{
    uint32_t all = REP4_AUDIO_OUT_RATES;
    assert(rep4_audio_out_check(all, 16000, 1, 0) == REP_OK);
    assert(rep4_audio_out_check(all, 48000, 2, 100) == REP_OK);
    assert(rep4_audio_out_check(all, 44100, 1, 50) == REP_ERR_INVALID);
    assert(rep4_audio_out_check(all, 16000, 0, 50) == REP_ERR_INVALID);
    assert(rep4_audio_out_check(all, 16000, 3, 50) == REP_ERR_INVALID);
    assert(rep4_audio_out_check(all, 16000, 1, 101) == REP_ERR_INVALID);
    /* A rate the device does not offer. */
    assert(rep4_audio_out_check(REP_AUDIO_RATE_16000, 48000, 1, 50) == REP_ERR_INVALID);
    assert(rep4_audio_out_check(REP_AUDIO_RATE_16000, 16000, 1, 50) == REP_OK);
    assert(rep4_audio_out_check(0, 16000, 1, 50) == REP_ERR_INVALID);
}

static void expect_end(uint32_t system, int32_t result, uint16_t reason)
{
    rep4_audio_out_end_t end;
    memset(&end, 0xA5, sizeof(end));
    rep4_audio_out_end(system, 7, &end);
    assert(end.result == result && end.end.reason == reason);
    assert(end.end.underruns == 7 && end.end.reserved == 0);
}

static void test_end(void)
{
    /* System reasons (roundie_audio.h ROUNDIE_AUDIO_END_*; audio4.c asserts them). */
    expect_end(1, REP_OK, REP_AUDIO_OUT_END_DRAINED);
    expect_end(2, REP_ERR_CANCELLED, 0); /* closed: nobody receives it */
    expect_end(3, REP_ERR_UNAVAILABLE, REP_AUDIO_OUT_END_PREEMPTED);
    expect_end(4, REP_ERR_IO, REP_AUDIO_OUT_END_FAILED);
    expect_end(0, REP_ERR_CANCELLED, 0);
    expect_end(99, REP_ERR_CANCELLED, 0);
    /* The service's own. */
    expect_end(REP4_AUDIO_END_SERVICE | REP_AUDIO_OUT_END_SUSPENDED, REP_ERR_UNAVAILABLE, REP_AUDIO_OUT_END_SUSPENDED);
    expect_end(REP4_AUDIO_END_SERVICE | REP_AUDIO_OUT_END_STOPPED, REP_ERR_UNAVAILABLE, REP_AUDIO_OUT_END_STOPPED);
}

static void test_phase(void)
{
    assert(rep4_audio_out_phase(ROUNDIE_PLAYBACK_WAITING, false) == REP_AUDIO_OUT_WAITING);
    assert(rep4_audio_out_phase(ROUNDIE_PLAYBACK_PLAYING, false) == REP_AUDIO_OUT_PLAYING);
    assert(rep4_audio_out_phase(ROUNDIE_PLAYBACK_UNDERRUN, false) == REP_AUDIO_OUT_UNDERRUN);
    assert(rep4_audio_out_phase(ROUNDIE_PLAYBACK_PAUSED, false) == REP_AUDIO_OUT_PAUSED);
    assert(rep4_audio_out_phase(200, false) == REP_AUDIO_OUT_WAITING);
    for (uint8_t phase = 0; phase < 5; phase++) {
        assert(rep4_audio_out_phase(phase, true) == REP_AUDIO_OUT_DRAINING);
    }
}

static void test_event(void)
{
    rep_event_v4_t event;
    memset(&event, 0xA5, sizeof(event));
    rep4_audio_out_state_event(REP_AUDIO_OUT_UNDERRUN, 3, 42, 123456, &event);
    assert(event.service == REP_SVC_AUDIO_OUT && event.kind == REP_AUDIO_OUT_EVENT_STATE);
    assert(event.revision == 42 && event.monotonic_us == 123456 && event.flags == 0);
    assert(event.handle == 0 && event.correlation == 0 && event.status == 0 && event.dropped == 0);
    assert(event.payload_length == sizeof(rep_audio_out_state_event_t));
    rep_audio_out_state_event_t payload;
    memcpy(&payload, event.data, sizeof(payload));
    assert(payload.phase == REP_AUDIO_OUT_UNDERRUN && payload.underruns == 3 && payload.reserved == 0);
    for (uint32_t i = sizeof(payload); i < REP_EVENT_DATA_SIZE; i++) {
        assert(event.data[i] == 0);
    }
}

int main(void)
{
    test_rates();
    test_check();
    test_end();
    test_phase();
    test_event();
    puts("ABI4 audio_out state: rates, arguments, end reasons, phases, state event PASS");
    return 0;
}
