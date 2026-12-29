/* ABI 4 audio_out service diagnostic application (EXPERIMENTAL; ABI 4 is not
 * frozen; docs/rep4-diag.md, docs/device-services.md section 12.6).
 *
 * Built only from the public SDK: one ELF for every board. Rates, the ring
 * and the prebuffer are learnt at run time. A quiet triangle tone is played.
 *
 * on_start: discovery, describe and argument checks, a state subscription,
 * then the phases, each one session:
 *   PLAY     PLAY_MS of tone, then finish(): DRAINING, then the completion
 *            DRAINED with REP_OK and no underrun; writes after finish()
 *            refused; a second open BUSY while it plays.
 *   STARVE   PREFILL_MS written once, then nothing: UNDERRUN, then PAUSED.
 *            Feeding again returns to PLAYING; logs "DIAG audio ready for
 *            tone" and keeps feeding. The host plays a system tone: the
 *            completion is PREEMPTED with REP_ERR_UNAVAILABLE.
 *   RETRY    open() every tick: BUSY while the tone plays, then a session;
 *            logs "DIAG audio ready for suspend". The host suspends and
 *            resumes: the completion is SUSPENDED.
 *   CLOSE    a session closed with handle_close while it plays: no
 *            completion, and the speaker is free again soon after.
 * The result goes to "audio_out.txt" through the storage service; the host
 * reads it with RE1 APPDATA, so no log line decides it.
 *
 * audio_out.txt, one "key=value" per line: instance, pass, fail, failed,
 * phase, features, rates, channels_max, prebuffer_ms, buffer_bytes, sessions,
 * written, start_us, drain_us, drain_expected_us, write_ns, state_events,
 * underruns, paused_us, busy_retries, preempt_reason, suspend_reason,
 * close_free_us, after_close, tick_us, ended_writes, paused_status,
 * paused_phase, paused_buffered, paused_underruns, unexpected_status,
 * unexpected_reason, unexpected_phase, done=1. */
#include "rep/rep4.h"
#include "rep/rep4_audio_out.h"
#include "rep/rep4_storage.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_AUDIO_OUT, 1, 0),
              REP4_REQUIRE(REP_SVC_STORAGE, 1, 0, 0, 0));

#define TIMEOUT_US 45000000U
#define TICK_US 20000U /* wanted; raised to the device's timer minimum */
#define RATE 16000U
#define VOLUME 30U
#define FRAME_BYTES 2U
#define BYTES_PER_MS (RATE * FRAME_BYTES / 1000U)
#define PLAY_MS 1000U
#define PREFILL_MS 200U
#define CHUNK_BYTES 2048U
#define FAILED_NAMES 200U
#define REPORT_BYTES 1000U

enum {
    PHASE_START = 0,
    PHASE_PLAY,
    PHASE_DRAIN,   /* after finish(): waiting for the completion */
    PHASE_STARVE,  /* not fed: UNDERRUN, then PAUSED */
    PHASE_REFEED,  /* fed again until PLAYING */
    PHASE_TONE,    /* fed; waiting for the host's tone to preempt */
    PHASE_RETRY,   /* opening until the tone is over */
    PHASE_SUSPEND, /* fed; waiting for the host's suspend and resume */
    PHASE_CLOSE,   /* closed by handle: opening until the speaker is free */
    PHASE_DONE,
};

static const rep_core_v1_t *core;
static const rep_audio_out_service_v1_t *audio;
static const rep_storage_service_v1_t *storage;
static uint32_t instance;

static struct {
    uint32_t pass;
    uint32_t fail;
    char failed[FAILED_NAMES];
    uint32_t failed_length;
    uint32_t phase;
    uint32_t features;
    rep_audio_out_info_t info;
    rep_handle_t session;
    rep_handle_t subscription;
    rep_handle_t tick;
    rep_handle_t timeout;
    rep_handle_t report_write;
    uint32_t sessions;
    uint32_t written;        /* bytes of the current session */
    uint32_t written_total;
    uint32_t wave;           /* triangle phase */
    uint64_t opened_us;
    int64_t start_us;        /* open to PLAYING of the first session */
    uint64_t finished_us;
    int64_t drain_us;        /* finish() to the DRAINED completion */
    uint32_t drain_expected_us;
    uint64_t write_ns_sum;
    uint32_t writes;
    uint32_t state_events;
    uint32_t seen;           /* REP_AUDIO_OUT_* phases seen this session, bit per phase */
    uint32_t last_revision;
    uint32_t underruns;      /* reported in the STARVE session's completion */
    uint64_t underrun_us;
    int64_t paused_us;       /* UNDERRUN to PAUSED */
    uint32_t busy_retries;
    uint32_t preempt_reason;
    uint32_t suspend_reason;
    uint64_t closed_us;
    int64_t close_free_us;
    uint32_t after_close;    /* events for a closed session */
    rep_handle_t closed;
    uint32_t tick_us;
    uint32_t ended_writes;   /* writes refused between the end and its completion */
    uint32_t paused_phase;   /* state() at the PAUSED event */
    uint32_t paused_buffered;
    uint32_t paused_underruns;
    int32_t paused_status;
    int32_t unexpected_status; /* a completion in no phase that expects one */
    uint32_t unexpected_reason;
    uint32_t unexpected_phase;
} diag;

static int16_t chunk[CHUNK_BYTES / 2U];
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
    field("rates", diag.info.rates);
    field("channels_max", diag.info.channels_max);
    field("prebuffer_ms", diag.info.prebuffer_ms);
    field("buffer_bytes", diag.info.buffer_bytes);
    field("sessions", diag.sessions);
    field("written", diag.written_total);
    field("start_us", diag.start_us);
    field("drain_us", diag.drain_us);
    field("drain_expected_us", diag.drain_expected_us);
    field("write_ns", diag.writes == 0 ? 0 : (int64_t)(diag.write_ns_sum / diag.writes));
    field("state_events", diag.state_events);
    field("underruns", diag.underruns);
    field("paused_us", diag.paused_us);
    field("busy_retries", diag.busy_retries);
    field("preempt_reason", diag.preempt_reason);
    field("suspend_reason", diag.suspend_reason);
    field("close_free_us", diag.close_free_us);
    field("after_close", diag.after_close);
    field("tick_us", diag.tick_us);
    field("ended_writes", diag.ended_writes);
    field("paused_status", diag.paused_status);
    field("paused_phase", diag.paused_phase);
    field("paused_buffered", diag.paused_buffered);
    field("paused_underruns", diag.paused_underruns);
    field("unexpected_status", diag.unexpected_status);
    field("unexpected_reason", diag.unexpected_reason);
    field("unexpected_phase", diag.unexpected_phase);
    text(report, sizeof(report), &report_length, "done=1\n");
    if (storage->write(instance, "audio_out.txt", report, report_length, &diag.report_write) != REP_OK) {
        log_line("DIAG audio report-write FAIL");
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

/* ---- sessions --------------------------------------------------------- */

static int32_t open_session(void)
{
    diag.written = 0;
    diag.seen = 0;
    diag.opened_us = now_us();
    int32_t result = audio->open(instance, RATE, 1, VOLUME, &diag.session);
    if (result == REP_OK) {
        diag.sessions++;
    }
    return result;
}

/* Writes up to `limit` bytes of tone (0: as much as the ring takes). */
static void feed(uint32_t limit)
{
    uint32_t budget = limit == 0 ? 0xFFFFFFFFU : limit;
    while (budget > 0) {
        uint32_t bytes = budget < CHUNK_BYTES ? budget : CHUNK_BYTES;
        bytes -= bytes % FRAME_BYTES;
        if (bytes == 0) {
            return;
        }
        uint32_t wave = diag.wave;
        for (uint32_t i = 0; i < bytes / 2U; i++) {
            /* 500 Hz triangle: 32 samples per period at 16 kHz. */
            uint32_t step = (wave + i) % 32U;
            int32_t level = step < 16U ? (int32_t)step : (int32_t)(32U - step);
            chunk[i] = (int16_t)((level - 8) * 1000);
        }
        uint64_t begin = now_us();
        int32_t accepted = audio->write(instance, diag.session, chunk, bytes);
        diag.write_ns_sum += (now_us() - begin) * 1000U;
        diag.writes++;
        if (accepted == REP_ERR_UNAVAILABLE && (diag.phase == PHASE_TONE || diag.phase == PHASE_SUSPEND)) {
            /* Ended by the system; its completion is on the way. */
            diag.ended_writes++;
            return;
        }
        if (accepted < 0) {
            check("write", 0);
            return;
        }
        check("write-frames", (accepted % (int32_t)FRAME_BYTES) == 0 && (uint32_t)accepted <= bytes);
        diag.wave = (wave + (uint32_t)accepted / 2U) % 32U;
        diag.written += (uint32_t)accepted;
        diag.written_total += (uint32_t)accepted;
        budget -= limit == 0 ? 0 : (uint32_t)accepted;
        if ((uint32_t)accepted < bytes) {
            return; /* the ring is full */
        }
    }
}

static void begin_starve(void)
{
    diag.phase = PHASE_STARVE;
    check("open-starve", open_session() == REP_OK);
    feed(PREFILL_MS * BYTES_PER_MS);
}

static void begin_retry(void)
{
    diag.phase = PHASE_RETRY;
    diag.session = 0;
}

/* The completion of a session. */
static void completed(const rep_event_v4_t *event)
{
    if (event->handle != diag.session) {
        diag.after_close++;
        (void)core->handle_close(instance, event->handle);
        return;
    }
    rep_audio_out_end_t end;
    check("end-length", event->payload_length == sizeof(end));
    copy(&end, event->data, sizeof(end));
    check("end-terminal", (event->flags & REP_EVENT_F_TERMINAL) != 0);
    /* Ended: refused, until the handle is closed. */
    check("write-ended", audio->write(instance, diag.session, chunk, 2) == REP_ERR_UNAVAILABLE);
    check("end-close", core->handle_close(instance, diag.session) == REP_OK);
    diag.session = 0;
    if (diag.phase == PHASE_DRAIN) {
        diag.drain_us = (int64_t)(event->monotonic_us - diag.finished_us);
        check("drained", event->status == REP_OK && end.reason == REP_AUDIO_OUT_END_DRAINED);
        check("drained-underruns", end.underruns == 0);
        begin_starve();
    } else if (diag.phase == PHASE_TONE) {
        diag.preempt_reason = end.reason;
        diag.underruns = end.underruns;
        check("preempted", event->status == REP_ERR_UNAVAILABLE && end.reason == REP_AUDIO_OUT_END_PREEMPTED);
        check("starve-underruns", end.underruns >= 1U);
        begin_retry();
    } else if (diag.phase == PHASE_SUSPEND) {
        diag.suspend_reason = end.reason;
        check("suspended", event->status == REP_ERR_UNAVAILABLE && end.reason == REP_AUDIO_OUT_END_SUSPENDED);
        diag.phase = PHASE_CLOSE;
        check("open-close", open_session() == REP_OK);
        feed(PREFILL_MS * BYTES_PER_MS);
        diag.closed = diag.session;
        check("close", core->handle_close(instance, diag.session) == REP_OK);
        diag.closed_us = now_us();
        diag.session = 0;
    } else {
        diag.unexpected_status = event->status;
        diag.unexpected_reason = end.reason;
        diag.unexpected_phase = diag.phase;
        check("end-unexpected", 0);
        finish_diag();
    }
}

static void state_event(const rep_event_v4_t *event)
{
    rep_audio_out_state_event_t payload;
    check("state-length", event->payload_length == sizeof(payload));
    copy(&payload, event->data, sizeof(payload));
    if (diag.state_events > 0) {
        check("state-revision", event->revision > diag.last_revision);
    }
    diag.last_revision = event->revision;
    diag.state_events++;
    if (diag.session == 0) {
        return; /* a state of a session already ended or closed */
    }
    check("state-phase", payload.phase >= REP_AUDIO_OUT_WAITING && payload.phase <= REP_AUDIO_OUT_DRAINING);
    diag.seen |= 1U << (payload.phase & 31U);
    if (payload.phase == REP_AUDIO_OUT_PLAYING && diag.phase == PHASE_PLAY && diag.start_us == 0) {
        diag.start_us = (int64_t)(event->monotonic_us - diag.opened_us);
    }
    if (diag.phase == PHASE_STARVE) {
        if (payload.phase == REP_AUDIO_OUT_UNDERRUN && diag.underrun_us == 0) {
            diag.underrun_us = event->monotonic_us;
        } else if (payload.phase == REP_AUDIO_OUT_PAUSED) {
            diag.paused_us = (int64_t)(event->monotonic_us - diag.underrun_us);
            check("starve-underrun", diag.underrun_us != 0);
            rep_audio_out_state_t state;
            state.struct_size = sizeof(state);
            diag.paused_status = audio->state(instance, diag.session, &state);
            diag.paused_phase = state.phase;
            diag.paused_buffered = state.buffered_bytes;
            diag.paused_underruns = state.underruns;
            /* PREFILL_MS is no whole number of chunks: the remainder waits. */
            check("state-paused", diag.paused_status == REP_OK && state.phase == REP_AUDIO_OUT_PAUSED &&
                                      state.buffered_bytes == (PREFILL_MS * BYTES_PER_MS) %
                                                                  (REP_AUDIO_OUT_CHUNK_FRAMES * FRAME_BYTES) &&
                                      state.underruns >= 1U);
            diag.phase = PHASE_REFEED;
        }
    } else if (diag.phase == PHASE_REFEED && payload.phase == REP_AUDIO_OUT_PLAYING) {
        diag.phase = PHASE_TONE;
        log_line("DIAG audio ready for tone");
    }
}

static void tick(void)
{
    if (diag.phase == PHASE_PLAY) {
        if (diag.written < PLAY_MS * BYTES_PER_MS) {
            feed(PLAY_MS * BYTES_PER_MS - diag.written);
            return;
        }
        rep_handle_t second = 0;
        check("open-busy", audio->open(instance, RATE, 1, VOLUME, &second) == REP_ERR_BUSY && second == 0);
        rep_audio_out_state_t state;
        state.struct_size = sizeof(state);
        check("state", audio->state(instance, diag.session, &state) == REP_OK &&
                           state.buffered_bytes + state.writable_bytes <= diag.info.buffer_bytes);
        diag.drain_expected_us = state.buffered_bytes * 1000U / BYTES_PER_MS; /* the ring only */
        diag.finished_us = now_us();
        check("finish", audio->finish(instance, diag.session) == REP_OK);
        check("write-finished", audio->write(instance, diag.session, chunk, 2) == REP_ERR_INVALID);
        check("state-draining", audio->state(instance, diag.session, &state) == REP_OK &&
                                    state.phase == REP_AUDIO_OUT_DRAINING && state.writable_bytes == 0);
        diag.phase = PHASE_DRAIN;
    } else if (diag.phase == PHASE_REFEED || diag.phase == PHASE_TONE || diag.phase == PHASE_SUSPEND) {
        if (diag.session != 0) {
            feed(0);
        }
    } else if (diag.phase == PHASE_RETRY) {
        int32_t result = open_session();
        if (result == REP_ERR_BUSY) {
            diag.busy_retries++;
        } else {
            check("open-retry", result == REP_OK);
            diag.phase = PHASE_SUSPEND;
            feed(0);
            log_line("DIAG audio ready for suspend");
        }
    } else if (diag.phase == PHASE_CLOSE) {
        int32_t result = open_session();
        if (result == REP_OK) {
            diag.close_free_us = (int64_t)(now_us() - diag.closed_us);
            check("close-free", diag.close_free_us < 500000);
            check("close-silent", diag.after_close == 0);
            check("close-end", core->handle_close(instance, diag.session) == REP_OK);
            diag.session = 0;
            finish_diag();
        } else {
            check("close-busy", result == REP_ERR_BUSY);
        }
    }
}

/* ---- callbacks -------------------------------------------------------- */

static void describe_checks(void)
{
    rep_audio_out_info_t *info = &diag.info;
    info->struct_size = sizeof(*info);
    check("describe", audio->describe(instance, info) == REP_OK);
    check("describe-rates", (info->rates & REP_AUDIO_RATE_16000) != 0 && (info->rates & ~0x1FU) == 0);
    check("describe-channels", info->channels_max == 1U || info->channels_max == 2U);
    check("describe-buffer", info->buffer_bytes >= 4096U && info->prebuffer_ms > 0);
    check("describe-chunk", info->chunk_frames > 0 && info->chunk_frames <= info->buffer_bytes / 2U);
    check("describe-features", (diag.features & REP_AUDIO_OUT_F_PCM16) != 0);
    rep_audio_out_info_t small;
    small.struct_size = 8;
    check("describe-small", audio->describe(instance, &small) == REP_ERR_INVALID);
    rep_handle_t handle = 1;
    check("open-rate", audio->open(instance, 44100U, 1, VOLUME, &handle) == REP_ERR_INVALID && handle == 0);
    check("open-channels", audio->open(instance, RATE, 3, VOLUME, &handle) == REP_ERR_INVALID);
    check("open-volume", audio->open(instance, RATE, 1, 101, &handle) == REP_ERR_INVALID);
    check("subscribe-topic", audio->subscribe(instance, 2, 0, &handle) == REP_ERR_INVALID);
    check("subscribe-flags", audio->subscribe(instance, REP_AUDIO_OUT_TOPIC_STATE, 1, &handle) == REP_ERR_INVALID);
}

static int32_t init(const rep_context_v4_t *context)
{
    instance = context->instance;
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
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
    if (core->service_info(instance, REP_SVC_AUDIO_OUT, &info) != REP_OK || info.state != REP_SVC_PRESENT) {
        /* No speaker on this device: nothing to check, and no fault. */
        finish_diag();
        return REP_OK;
    }
    diag.features = info.features[0];
    table = (const void *)0;
    check("audio-get", core->service_get(instance, REP_SVC_AUDIO_OUT, 1, 0, &table) == REP_OK);
    audio = table;
    if (audio == (const void *)0) {
        finish_diag();
        return REP_OK;
    }
    check("audio-table", audio->header.service == REP_SVC_AUDIO_OUT && audio->header.struct_size >= sizeof(*audio));
    describe_checks();
    check("subscribe", audio->subscribe(instance, REP_AUDIO_OUT_TOPIC_STATE, 0, &diag.subscription) == REP_OK);
    rep_limits_t limits;
    limits.struct_size = sizeof(limits);
    check("limits", core->limits(instance, &limits) == REP_OK);
    diag.tick_us = limits.timer_min_period_us > TICK_US ? limits.timer_min_period_us : TICK_US;
    /* The ring must outlast a tick with room to spare. */
    check("ring-tick", diag.info.buffer_bytes / BYTES_PER_MS * 1000U >= 4U * diag.tick_us);
    check("tick", core->timer_start(instance, diag.tick_us, 0, &diag.tick) == REP_OK);
    diag.phase = PHASE_PLAY;
    check("open-play", open_session() == REP_OK);
    feed(0);
    log_line("DIAG audio started");
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    if (event->service == REP_SVC_AUDIO_OUT && event->kind == REP_EVENT_COMPLETED) {
        completed(event);
    } else if (event->service == REP_SVC_AUDIO_OUT && event->kind == REP_AUDIO_OUT_EVENT_STATE) {
        state_event(event);
    } else if (event->service == REP_SVC_CORE && event->handle == diag.tick && diag.tick != 0) {
        tick();
    } else if (event->service == REP_SVC_CORE && event->handle == diag.timeout) {
        check("timeout", diag.phase == PHASE_DONE);
        write_report();
    } else if (event->service == REP_SVC_STORAGE && event->kind == REP_EVENT_COMPLETED &&
               event->handle == diag.report_write) {
        (void)core->handle_close(instance, diag.report_write);
        log_line(event->status == REP_OK ? "DIAG audio report written" : "DIAG audio report-write FAIL");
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
