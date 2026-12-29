/* ABI 4 audio_in service diagnostic application (EXPERIMENTAL; ABI 4 is not
 * frozen; docs/rep4-diag.md, docs/device-services.md section 12.7).
 *
 * Built only from the public SDK: one ELF for every board. The manifest
 * declares the microphone permission. Rates, channels and the ring are learnt
 * at run time.
 *
 * on_start: discovery, permission, describe and argument checks, a level
 * subscription, then the phases:
 *   RECORD   a 16 kHz session (stereo when offered) read every tick until
 *            RECORD_MS of audio is in: reads return whole frames, the
 *            counts add up (read + buffered = frames, no overrun), level
 *            events arrive with growing frame counts; a second open is BUSY.
 *            The 1 kHz content of this quiet audio is the reference (its
 *            quietest window, see WINDOW_BLOCKS).
 *   DUPLEX   audio_out at another rate is BUSY (one I2S clock); at 16 kHz it
 *            plays a 1 kHz sine while recording continues. After SETTLE_MS
 *            the 1 kHz content of TONE_MS of recording must be TONE_RATIO
 *            times the reference: the microphone hears the speaker, so the
 *            result does not rest on a log line. The speaker session is
 *            closed; logs "DIAG mic ready for suspend".
 *   SUSPEND  the host suspends and resumes: the completion is SUSPENDED
 *            with REP_ERR_UNAVAILABLE and the session's counts.
 *   CLOSE    a new session is closed with handle_close at once: no
 *            completion, and the microphones are free again soon after.
 * The result goes to "audio_in.txt" through the storage service; the host
 * reads it with RE1 APPDATA.
 *
 * audio_in.txt, one "key=value" per line: instance, pass, fail, failed,
 * phase, features, permission, rates, channels, microphones, buffer_bytes,
 * warmup_ms, tick_us, first_data_us, read_bytes, read_calls, read_ns,
 * level_events, overruns, quiet_abs0, quiet_abs1, quiet_1k0, quiet_1k1,
 * tone_1k0, tone_1k1, quiet_mean0, tone_mean0, tone_blocks, out_busy, suspend_reason,
 * suspend_frames, close_free_us, after_close, busy_retries,
 * unexpected_status, unexpected_reason, unexpected_phase, slowest_us,
 * slowest_phase, slowest_service, slowest_kind, start_us, done=1. The 1 kHz
 * levels are amplitudes in LSB (mean over 256-frame blocks). */
#include "rep/rep4.h"
#include "rep/rep4_audio_in.h"
#include "rep/rep4_audio_out.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, REP_PERMISSION_MIC,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_AUDIO_OUT, 1, 0),
              REP4_USE(REP_SVC_AUDIO_IN, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 45000000U
#define TICK_US 20000U /* wanted; raised to the device's timer minimum */
#define RATE 16000U
#define OTHER_RATE 8000U
#define RECORD_MS 1000U
#define SETTLE_MS 300U /* after the speaker plays: codec start, room */
#define TONE_MS 500U
#define TONE_RATIO 8
#define VOLUME 60U
#define BLOCK_FRAMES 256U /* sixteen 1 kHz periods at 16 kHz */
/* 1 kHz levels are those of the quietest ~100 ms window, for the reference and
 * for the tone alike: a burst of room noise raises some windows, not all, and
 * a silent speaker leaves the tone's quietest window at the room's floor. */
#define WINDOW_BLOCKS 6U
#define READ_BYTES 2048U
#define OUT_BYTES 1024U
#define CLOSE_FREE_US 500000
#define FAILED_NAMES 200U
#define REPORT_BYTES 1200U

enum {
    PHASE_START = 0,
    PHASE_RECORD,
    PHASE_SETTLE,  /* the speaker plays; mic data not yet counted */
    PHASE_TONE,    /* counting the tone */
    PHASE_SUSPEND, /* waiting for the host's suspend and resume */
    PHASE_CLOSE,   /* opening until the microphones are free, then closing at once */
    PHASE_FREE,    /* closed by handle: opening until the microphones are free */
    PHASE_DONE,
};

/* sin(2 pi k / 16) in Q14: one 1 kHz period at 16 kHz. */
static const int16_t sine[16] = {
    0, 6270, 11585, 15137, 16384, 15137, 11585, 6270, 0, -6270, -11585, -15137, -16384, -15137, -11585, -6270,
};

static const rep_core_v1_t *core;
static const rep_audio_in_service_v1_t *input;
static const rep_audio_out_service_v1_t *output;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

/* The 1 kHz content of one channel, block by block. */
typedef struct {
    int32_t i;
    int32_t q;
    uint64_t magnitude_sum; /* |I| + |Q| per block */
    uint64_t abs_sum;
    uint32_t samples;
    uint64_t window_sum;  /* magnitude of the current WINDOW_BLOCKS */
    uint64_t window_min;  /* the quietest complete window; UINT64_MAX: none */
} detector_t;

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t phase;
    uint32_t features;
    uint32_t permission;
    rep_audio_in_info_t info;
    uint32_t channels;
    rep_handle_t session;
    rep_handle_t speaker;
    rep_handle_t subscription;
    rep_handle_t tick;
    rep_handle_t timeout;
    rep_handle_t report_write;
    uint32_t tick_us;
    uint64_t opened_us;
    int64_t first_data_us;
    uint32_t session_bytes;  /* read in the current session */
    uint32_t read_bytes;     /* in every session */
    uint32_t read_calls;
    uint64_t read_ns_sum;
    uint32_t level_events;
    uint32_t last_level_frames;
    uint32_t last_revision;
    uint32_t overruns;
    uint32_t phase_frames;   /* frames counted in the current phase */
    uint32_t sine_index;     /* position in `sine`, continuous over reads */
    uint32_t block_fill;
    detector_t detector[2];
    uint32_t blocks;
    uint32_t quiet_abs[2];
    uint32_t quiet_1k[2];
    uint32_t tone_1k[2];
    uint32_t quiet_mean;
    uint32_t tone_mean;
    uint32_t tone_blocks;
    uint32_t out_wave;
    int32_t out_busy;        /* audio_out at OTHER_RATE */
    uint32_t suspend_reason;
    uint32_t suspend_frames;
    uint64_t closed_us;
    int64_t close_free_us;
    uint32_t after_close;
    uint32_t busy_retries;
    int32_t unexpected_status;
    uint32_t unexpected_reason;
    uint32_t unexpected_phase;
    int64_t slowest_us;      /* the longest on_event, as this application times it */
    uint32_t slowest_phase;  /* the phase it began in */
    uint32_t slowest_service;
    uint32_t slowest_kind;
    int64_t start_us;        /* on_start */
} diag;

static int16_t pcm[READ_BYTES / 2U];
static int16_t tone[OUT_BYTES / 2U];
static char report[REPORT_BYTES];
static uint32_t report_length;

/* ---- text ------------------------------------------------------------- */

static void text(char *out, uint32_t capacity, uint32_t *length, const char *value)
{
    while (*value != '\0' && *length + 1U < capacity) {
        out[*length] = *value;
        (*length)++;
        value++;
    }
}

static void number(char *out, uint32_t capacity, uint32_t *length, int64_t value)
{
    char digits[20];
    uint32_t count = 0;
    uint64_t magnitude = value < 0 ? (uint64_t)(-(value + 1)) + 1U : (uint64_t)value;
    if (value < 0) {
        text(out, capacity, length, "-");
    }
    do {
        digits[count] = (char)('0' + (int)(magnitude % 10U));
        count++;
        magnitude /= 10U;
    } while (magnitude != 0 && count < sizeof(digits));
    while (count > 0 && *length + 1U < capacity) {
        count--;
        out[*length] = digits[count];
        (*length)++;
    }
}

static void field(const char *name, int64_t value)
{
    text(report, sizeof(report), &report_length, name);
    text(report, sizeof(report), &report_length, "=");
    number(report, sizeof(report), &report_length, value);
    text(report, sizeof(report), &report_length, "\n");
}

static void log_line(const char *value)
{
    char line[REP_LOG_MAX_BYTES];
    uint32_t length = 0;
    text(line, sizeof(line), &length, value);
    (void)core->log(instance, REP_LOG_INFO, line, length);
}

static void check(const char *name, int condition)
{
    if (condition) {
        diag.pass++;
        return;
    }
    diag.fail++;
    if (diag.failed_length != 0) {
        text(diag.failed, sizeof(diag.failed), &diag.failed_length, ",");
    }
    text(diag.failed, sizeof(diag.failed), &diag.failed_length, name);
}

static uint64_t now_us(void)
{
    uint64_t now = 0;
    (void)core->monotonic_us(instance, &now);
    return now;
}

static void copy(void *to, const void *from, uint32_t length)
{
    uint8_t *out = to;
    const uint8_t *in = from;
    for (uint32_t i = 0; i < length; i++) {
        out[i] = in[i];
    }
}

static int32_t magnitude(int32_t value)
{
    return value < 0 ? -value : value;
}

/* ---- report ----------------------------------------------------------- */

static void write_report(void)
{
    if (diag.report_write != 0) {
        return;
    }
    report_length = 0;
    field("instance", instance);
    field("pass", diag.pass);
    field("fail", diag.fail);
    text(report, sizeof(report), &report_length, "failed=");
    text(report, sizeof(report), &report_length, diag.failed);
    text(report, sizeof(report), &report_length, "\n");
    field("phase", diag.phase);
    field("features", diag.features);
    field("permission", diag.permission);
    field("rates", diag.info.rates);
    field("channels", diag.channels);
    field("microphones", diag.info.microphones);
    field("buffer_bytes", diag.info.buffer_bytes);
    field("warmup_ms", diag.info.warmup_ms);
    field("tick_us", diag.tick_us);
    field("first_data_us", diag.first_data_us);
    field("read_bytes", diag.read_bytes);
    field("read_calls", diag.read_calls);
    field("read_ns", diag.read_calls == 0 ? 0 : (int64_t)(diag.read_ns_sum / diag.read_calls));
    field("level_events", diag.level_events);
    field("overruns", diag.overruns);
    field("quiet_abs0", diag.quiet_abs[0]);
    field("quiet_abs1", diag.quiet_abs[1]);
    field("quiet_1k0", diag.quiet_1k[0]);
    field("quiet_1k1", diag.quiet_1k[1]);
    field("tone_1k0", diag.tone_1k[0]);
    field("tone_1k1", diag.tone_1k[1]);
    field("quiet_mean0", diag.quiet_mean);
    field("tone_mean0", diag.tone_mean);
    field("tone_blocks", diag.tone_blocks);
    field("out_busy", diag.out_busy);
    field("suspend_reason", diag.suspend_reason);
    field("suspend_frames", diag.suspend_frames);
    field("close_free_us", diag.close_free_us);
    field("after_close", diag.after_close);
    field("busy_retries", diag.busy_retries);
    field("unexpected_status", diag.unexpected_status);
    field("unexpected_reason", diag.unexpected_reason);
    field("unexpected_phase", diag.unexpected_phase);
    field("slowest_us", diag.slowest_us);
    field("slowest_phase", diag.slowest_phase);
    field("slowest_service", diag.slowest_service);
    field("slowest_kind", diag.slowest_kind);
    field("start_us", diag.start_us);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "audio_in.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG mic report-write FAIL");
    }
}

static void finish_diag(void)
{
    diag.phase = PHASE_DONE;
    if (diag.tick != 0) {
        (void)core->handle_close(instance, diag.tick);
        diag.tick = 0;
    }
    write_report();
}

/* ---- analysis --------------------------------------------------------- */

static void detectors_reset(void)
{
    for (uint32_t c = 0; c < 2U; c++) {
        diag.detector[c].i = 0;
        diag.detector[c].q = 0;
        diag.detector[c].magnitude_sum = 0;
        diag.detector[c].abs_sum = 0;
        diag.detector[c].samples = 0;
        diag.detector[c].window_sum = 0;
        diag.detector[c].window_min = UINT64_MAX;
    }
    diag.blocks = 0;
    diag.block_fill = 0;
    diag.phase_frames = 0;
}

/* Correlates frames with a 1 kHz sine and cosine, a block at a time. */
static void analyse(const int16_t *samples, uint32_t frames)
{
    for (uint32_t f = 0; f < frames; f++) {
        int32_t sin_q14 = sine[diag.sine_index];
        int32_t cos_q14 = sine[(diag.sine_index + 4U) % 16U];
        for (uint32_t c = 0; c < diag.channels; c++) {
            int32_t x = samples[f * diag.channels + c];
            detector_t *d = &diag.detector[c];
            d->i += (x * cos_q14) >> 14;
            d->q += (x * sin_q14) >> 14;
            d->abs_sum += (uint32_t)magnitude(x);
            d->samples++;
        }
        diag.sine_index = (diag.sine_index + 1U) % 16U;
        diag.block_fill++;
        if (diag.block_fill == BLOCK_FRAMES) {
            for (uint32_t c = 0; c < diag.channels; c++) {
                detector_t *d = &diag.detector[c];
                uint32_t block = (uint32_t)(magnitude(d->i) + magnitude(d->q));
                d->magnitude_sum += block;
                d->window_sum += block;
                if ((diag.blocks + 1U) % WINDOW_BLOCKS == 0) {
                    d->window_min = d->window_sum < d->window_min ? d->window_sum : d->window_min;
                    d->window_sum = 0;
                }
                d->i = 0;
                d->q = 0;
            }
            diag.block_fill = 0;
            diag.blocks++;
        }
    }
}

/* Amplitude in LSB of a sine whose |I| + |Q| per block averaged this much
 * (|I| + |Q| lies between N A / 2 and N A / sqrt 2: an estimate). */
static uint32_t level_1k(uint32_t c)
{
    if (diag.detector[c].window_min == UINT64_MAX || diag.blocks == 0) {
        return 0;
    }
    return (uint32_t)(diag.detector[c].window_min / WINDOW_BLOCKS * 2U / BLOCK_FRAMES);
}

/* The mean over the whole phase, reported beside it. */
static uint32_t mean_1k(uint32_t c)
{
    if (diag.blocks == 0) {
        return 0;
    }
    return (uint32_t)(diag.detector[c].magnitude_sum / diag.blocks * 2U / BLOCK_FRAMES);
}

/* ---- sessions --------------------------------------------------------- */

static int32_t open_session(void)
{
    diag.session_bytes = 0;
    diag.opened_us = now_us();
    return input->open(instance, RATE, diag.channels, 0, &diag.session);
}

/* Reads what is buffered; returns the frames read. */
static uint32_t drain_input(void)
{
    uint32_t frame_bytes = diag.channels * 2U;
    uint32_t total = 0;
    for (;;) {
        uint64_t begin = now_us();
        int32_t got = input->read(instance, diag.session, pcm, sizeof(pcm));
        diag.read_ns_sum += (now_us() - begin) * 1000U;
        diag.read_calls++;
        if (got == REP_ERR_UNAVAILABLE && diag.phase == PHASE_SUSPEND) {
            return total; /* ended by the system; its completion is on the way */
        }
        if (got < 0) {
            check("read", 0);
            return total;
        }
        check("read-frames", ((uint32_t)got % frame_bytes) == 0 && (uint32_t)got <= sizeof(pcm));
        if (got == 0) {
            return total;
        }
        if (diag.first_data_us == 0) {
            diag.first_data_us = (int64_t)(now_us() - diag.opened_us); /* the first session's */
        }
        diag.session_bytes += (uint32_t)got;
        diag.read_bytes += (uint32_t)got;
        uint32_t frames = (uint32_t)got / frame_bytes;
        diag.phase_frames += frames;
        if (diag.phase == PHASE_RECORD || diag.phase == PHASE_TONE) {
            analyse(pcm, frames);
        }
        total += frames;
        if ((uint32_t)got < sizeof(pcm)) {
            return total;
        }
    }
}

static void feed_speaker(void)
{
    for (;;) {
        for (uint32_t i = 0; i < OUT_BYTES / 2U; i++) {
            tone[i] = (int16_t)(sine[(diag.out_wave + i) % 16U] / 2);
        }
        int32_t accepted = output->write(instance, diag.speaker, tone, OUT_BYTES);
        if (accepted < 0) {
            check("speaker-write", 0);
            return;
        }
        diag.out_wave = (diag.out_wave + (uint32_t)accepted / 2U) % 16U;
        if ((uint32_t)accepted < OUT_BYTES) {
            return; /* the ring is full */
        }
    }
}

static void record_done(void)
{
    rep_handle_t second = 0;
    check("open-busy", input->open(instance, RATE, 1, 0, &second) == REP_ERR_BUSY && second == 0);
    rep_audio_in_state_t state;
    state.struct_size = sizeof(state);
    int32_t result = input->state(instance, diag.session, &state);
    check("state", result == REP_OK && state.phase == REP_AUDIO_IN_RECORDING);
    /* Every recorded frame was read or still waits: nothing was lost. */
    check("state-counts", result == REP_OK && state.overruns == 0 &&
                              (uint64_t)state.frames * diag.channels * 2U ==
                                  (uint64_t)diag.session_bytes + state.buffered_bytes);
    check("state-buffer", result == REP_OK && state.buffered_bytes <= diag.info.buffer_bytes);
    check("levels", diag.level_events > 0);
    for (uint32_t c = 0; c < diag.channels; c++) {
        diag.quiet_abs[c] = diag.detector[c].samples == 0
                                ? 0
                                : (uint32_t)(diag.detector[c].abs_sum / diag.detector[c].samples);
        diag.quiet_1k[c] = level_1k(c);
    }
    diag.quiet_mean = mean_1k(0);
    /* A live input is never digital zero. */
    check("quiet-live", diag.quiet_abs[0] > 0);

    if (output == (const void *)0) {
        log_line("DIAG mic ready for suspend");
        diag.phase = PHASE_SUSPEND;
        return;
    }
    rep_handle_t other = 1;
    diag.out_busy = output->open(instance, OTHER_RATE, 1, VOLUME, &other);
    check("speaker-rate-busy", diag.out_busy == REP_ERR_BUSY && other == 0);
    check("speaker-open", output->open(instance, RATE, 1, VOLUME, &diag.speaker) == REP_OK);
    diag.out_wave = 0;
    feed_speaker();
    detectors_reset();
    diag.phase = PHASE_SETTLE;
}

static void tone_done(void)
{
    uint32_t best_tone = 0;
    uint32_t best_quiet = 0;
    for (uint32_t c = 0; c < diag.channels; c++) {
        diag.tone_1k[c] = level_1k(c);
        if (diag.tone_1k[c] > best_tone) {
            best_tone = diag.tone_1k[c];
            best_quiet = diag.quiet_1k[c];
        }
    }
    diag.tone_blocks = diag.blocks;
    diag.tone_mean = mean_1k(0);
    check("tone-blocks", diag.blocks >= TONE_MS * (RATE / 1000U) / BLOCK_FRAMES - 1U);
    /* The microphone hears the speaker (quiet reference at least 1 LSB). */
    check("tone-heard", best_tone >= (uint32_t)TONE_RATIO * (best_quiet > 0 ? best_quiet : 1U));
    check("speaker-close", core->handle_close(instance, diag.speaker) == REP_OK);
    diag.speaker = 0;
    diag.phase = PHASE_SUSPEND;
    log_line("DIAG mic ready for suspend");
}

/* The completion of a session. */
static void completed(const rep_event_v4_t *event)
{
    if (event->handle != diag.session) {
        diag.after_close++;
        (void)core->handle_close(instance, event->handle);
        return;
    }
    rep_audio_in_end_t end;
    check("end-length", event->payload_length == sizeof(end));
    copy(&end, event->data, sizeof(end));
    check("end-terminal", (event->flags & REP_EVENT_F_TERMINAL) != 0);
    check("end-reserved", end.reserved == 0);
    /* Ended: refused, until the handle is closed. */
    check("read-ended", input->read(instance, diag.session, pcm, 4) == REP_ERR_UNAVAILABLE);
    check("end-close", core->handle_close(instance, diag.session) == REP_OK);
    diag.session = 0;
    diag.overruns += end.overruns;
    if (diag.phase == PHASE_SUSPEND) {
        diag.suspend_reason = end.reason;
        diag.suspend_frames = end.frames;
        check("suspended", event->status == REP_ERR_UNAVAILABLE && end.reason == REP_AUDIO_IN_END_SUSPENDED);
        check("suspended-frames", end.frames >= RECORD_MS * (RATE / 1000U));
        diag.phase = PHASE_CLOSE;
    } else {
        diag.unexpected_status = event->status;
        diag.unexpected_reason = end.reason;
        diag.unexpected_phase = diag.phase;
        check("end-unexpected", 0);
        finish_diag();
    }
}

static void level_event(const rep_event_v4_t *event)
{
    rep_audio_in_level_event_t payload;
    check("level-length", event->payload_length == sizeof(payload));
    copy(&payload, event->data, sizeof(payload));
    if (diag.level_events > 0) {
        check("level-revision", event->revision > diag.last_revision);
    }
    diag.last_revision = event->revision;
    diag.level_events++;
    if (diag.session == 0 || diag.phase != PHASE_RECORD) {
        return;
    }
    check("level-frames", payload.frames >= diag.last_level_frames);
    diag.last_level_frames = payload.frames;
}

static void tick(void)
{
    if (diag.phase == PHASE_RECORD) {
        (void)drain_input();
        if (diag.phase_frames >= RECORD_MS * (RATE / 1000U)) {
            record_done();
        }
    } else if (diag.phase == PHASE_SETTLE) {
        feed_speaker();
        (void)drain_input();
        if (diag.phase_frames >= SETTLE_MS * (RATE / 1000U)) {
            detectors_reset();
            diag.phase = PHASE_TONE;
        }
    } else if (diag.phase == PHASE_TONE) {
        feed_speaker();
        (void)drain_input();
        if (diag.phase_frames >= TONE_MS * (RATE / 1000U)) {
            tone_done();
        }
    } else if (diag.phase == PHASE_SUSPEND) {
        if (diag.session != 0) {
            (void)drain_input();
        }
    } else if (diag.phase == PHASE_CLOSE || diag.phase == PHASE_FREE) {
        int32_t result = open_session();
        if (result == REP_ERR_BUSY) {
            diag.busy_retries++;
            return;
        }
        check(diag.phase == PHASE_CLOSE ? "open-close" : "open-free", result == REP_OK);
        if (result != REP_OK) {
            finish_diag();
            return;
        }
        if (diag.phase == PHASE_CLOSE) {
            check("close", core->handle_close(instance, diag.session) == REP_OK);
            diag.closed_us = now_us();
            diag.session = 0;
            diag.phase = PHASE_FREE;
            return;
        }
        diag.close_free_us = (int64_t)(now_us() - diag.closed_us);
        check("close-free", diag.close_free_us < CLOSE_FREE_US);
        check("close-silent", diag.after_close == 0);
        check("close-end", core->handle_close(instance, diag.session) == REP_OK);
        diag.session = 0;
        finish_diag();
    }
}

/* ---- callbacks -------------------------------------------------------- */

static void describe_checks(void)
{
    rep_audio_in_info_t *info = &diag.info;
    info->struct_size = sizeof(*info);
    check("describe", input->describe(instance, info) == REP_OK);
    check("describe-rates", (info->rates & REP_AUDIO_RATE_16000) != 0 && (info->rates & ~0x1FU) == 0);
    check("describe-channels", info->channels_max == 1U || info->channels_max == 2U);
    check("describe-microphones", info->microphones >= 1U);
    check("describe-buffer", info->buffer_bytes >= 4096U && info->warmup_ms > 0);
    check("describe-reserved", info->reserved0 == 0);
    check("describe-chunk", info->chunk_frames > 0 && info->chunk_frames <= info->buffer_bytes / 2U);
    check("describe-features", (diag.features & REP_AUDIO_IN_F_PCM16) != 0);
    rep_audio_in_info_t small;
    small.struct_size = 8;
    check("describe-small", input->describe(instance, &small) == REP_ERR_INVALID);
    rep_handle_t handle = 1;
    check("open-rate", input->open(instance, 44100U, 1, 0, &handle) == REP_ERR_INVALID && handle == 0);
    check("open-channels", input->open(instance, RATE, 3, 0, &handle) == REP_ERR_INVALID);
    check("open-flags", input->open(instance, RATE, 1, 1, &handle) == REP_ERR_INVALID);
    check("subscribe-topic", input->subscribe(instance, 2, 0, &handle) == REP_ERR_INVALID);
    check("subscribe-flags", input->subscribe(instance, REP_AUDIO_IN_TOPIC_LEVEL, 1, &handle) == REP_ERR_INVALID);
}

static int32_t init(const rep_context_v4_t *context)
{
    instance = context->instance;
    return REP_OK;
}

static int32_t start_checks(void)
{
    const void *table = (const void *)0;
    if (core->service_get(instance, REP_SVC_STORAGE, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    storage = table;
    if (core->timer_start(instance, TIMEOUT_US, REP_TIMER_F_ONE_SHOT, &diag.timeout) != REP_OK) {
        return REP_ERR_LIMIT;
    }
    rep_service_info_t info;
    info.struct_size = sizeof(info);
    if (core->service_info(instance, REP_SVC_AUDIO_IN, &info) != REP_OK || info.state != REP_SVC_PRESENT) {
        /* No microphone on this device: nothing to check, and no fault. */
        finish_diag();
        return REP_OK;
    }
    diag.features = info.features[0];
    diag.permission = info.permission;
    check("permission", info.permission == REP_PERM_GRANTED);
    table = (const void *)0;
    check("input-get", core->service_get(instance, REP_SVC_AUDIO_IN, 1, 0, &table) == REP_OK);
    input = table;
    if (input == (const void *)0) {
        finish_diag();
        return REP_OK;
    }
    check("input-table", input->header.service == REP_SVC_AUDIO_IN && input->header.struct_size >= sizeof(*input));
    info.struct_size = sizeof(info);
    table = (const void *)0;
    if (core->service_info(instance, REP_SVC_AUDIO_OUT, &info) == REP_OK && info.state == REP_SVC_PRESENT &&
        core->service_get(instance, REP_SVC_AUDIO_OUT, 1, 0, &table) == REP_OK) {
        output = table;
    }
    describe_checks();
    diag.channels = diag.info.channels_max >= 2U ? 2U : 1U;
    check("subscribe", input->subscribe(instance, REP_AUDIO_IN_TOPIC_LEVEL, 0, &diag.subscription) == REP_OK);
    rep_limits_t limits;
    limits.struct_size = sizeof(limits);
    check("limits", core->limits(instance, &limits) == REP_OK);
    diag.tick_us = limits.timer_min_period_us > TICK_US ? limits.timer_min_period_us : TICK_US;
    /* The ring must outlast a tick with room to spare. */
    check("ring-tick", (uint64_t)diag.info.buffer_bytes * 1000000U / (RATE * diag.channels * 2U) >=
                           4U * (uint64_t)diag.tick_us);
    check("tick", core->timer_start(instance, diag.tick_us, 0, &diag.tick) == REP_OK);
    diag.phase = PHASE_RECORD;
    detectors_reset();
    check("open-record", open_session() == REP_OK);
    rep_audio_in_state_t state;
    state.struct_size = sizeof(state);
    check("state-starting", input->state(instance, diag.session, &state) == REP_OK &&
                                state.phase == REP_AUDIO_IN_STARTING && state.frames == 0);
    check("read-small", input->read(instance, diag.session, pcm, diag.channels * 2U - 1U) == 0);
    log_line("DIAG mic started");
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    uint64_t begin = now_us();
    int32_t result = start_checks();
    diag.start_us = (int64_t)(now_us() - begin);
    return result;
}

static void handle_event(const rep_event_v4_t *event)
{
    if (event->service == REP_SVC_AUDIO_IN && event->kind == REP_EVENT_COMPLETED) {
        completed(event);
    } else if (event->service == REP_SVC_AUDIO_IN && event->kind == REP_AUDIO_IN_EVENT_LEVEL) {
        level_event(event);
    } else if (event->service == REP_SVC_AUDIO_OUT && event->kind == REP_EVENT_COMPLETED) {
        /* The speaker session ended before it was closed. */
        check("speaker-ended", 0);
        (void)core->handle_close(instance, event->handle);
        diag.speaker = diag.speaker == event->handle ? 0 : diag.speaker;
    } else if (event->service == REP_SVC_CORE && event->handle == diag.tick && diag.tick != 0) {
        tick();
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        check("timeout", diag.phase == PHASE_DONE);
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG mic report written" : "DIAG mic report-write FAIL");
    }
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    uint32_t phase = diag.phase;
    uint64_t begin = now_us();
    handle_event(event);
    int64_t took = (int64_t)(now_us() - begin);
    if (took > diag.slowest_us) {
        diag.slowest_us = took;
        diag.slowest_phase = phase;
        diag.slowest_service = event->service;
        diag.slowest_kind = event->kind;
    }
    return REP_OK;
}

static int32_t lifecycle(const rep_context_v4_t *context)
{
    (void)context;
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    REP4_ABI, sizeof(rep_descriptor_v4_t), init, start, on_event, lifecycle, lifecycle, lifecycle, lifecycle,
};

__attribute__((visibility("default")))
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    if (table == (const rep_core_v1_t *)0 || table->header.service != REP_SVC_CORE || table->header.major != 1 ||
        table->header.struct_size < sizeof(rep_table_header_t)) {
        return (const rep_descriptor_v4_t *)0;
    }
    core = table;
    return &descriptor;
}
