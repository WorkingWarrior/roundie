/* Sound (ABI 4): a button plays a short folk tune ("Wlaz\xc5\x82 kotek na
 * p\xc5\x82otek") through audio_out, and stops it when pressed again. The app
 * generates 16 kHz mono PCM itself (integer sine table, 5 ms fades per note)
 * and feeds the session from a 50 ms timer: each tick it writes what fits.
 * When the tune is written it finishes the session, so the buffered end still
 * plays. Without audio the button is disabled. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_audio_out.h"
#include "rep/rep4_ui.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_UI, 1, 0, REP_UI_F_WIDGETS, 0),
              REP4_USE(REP_SVC_AUDIO_OUT, 1, 0));

#define SAMPLE_RATE 16000U
#define TICK_US 50000U
#define AMPLITUDE 16000         /* half of full scale */
#define FADE_SAMPLES 80U        /* 5 ms at 16 kHz */
#define GAP_SAMPLES 320U        /* 20 ms of silence after each note */
#define CHUNK_SAMPLES 1024U
#define BUTTON_COLOR 0x30d158
#define STOP_COLOR 0xff453a

typedef struct {
    uint16_t frequency_hz;
    uint16_t duration_ms;
} note_t;

/* G E E F D D C E G | G E E F D D C E C, one octave up for a small speaker. */
static const note_t tune[] = {
    {784, 300}, {659, 300}, {659, 300}, {698, 300}, {587, 300}, {587, 300}, {523, 300}, {659, 300}, {784, 600},
    {784, 300}, {659, 300}, {659, 300}, {698, 300}, {587, 300}, {587, 300}, {523, 300}, {659, 300}, {523, 600},
};
#define TUNE_NOTES (sizeof(tune) / sizeof(tune[0]))

static const int16_t sine[256] = {
    0, 804, 1608, 2410, 3212, 4011, 4808, 5602, 6393, 7179, 7962, 8739,
    9512, 10278, 11039, 11793, 12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594, 23170, 23731, 24279, 24811,
    25329, 25832, 26319, 26790, 27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971, 32137, 32285, 32412, 32521,
    32609, 32678, 32728, 32757, 32767, 32757, 32728, 32678, 32609, 32521, 32412, 32285,
    32137, 31971, 31785, 31580, 31356, 31113, 30852, 30571, 30273, 29956, 29621, 29268,
    28898, 28510, 28105, 27683, 27245, 26790, 26319, 25832, 25329, 24811, 24279, 23731,
    23170, 22594, 22005, 21403, 20787, 20159, 19519, 18868, 18204, 17530, 16846, 16151,
    15446, 14732, 14010, 13279, 12539, 11793, 11039, 10278, 9512, 8739, 7962, 7179,
    6393, 5602, 4808, 4011, 3212, 2410, 1608, 804, 0, -804, -1608, -2410,
    -3212, -4011, -4808, -5602, -6393, -7179, -7962, -8739, -9512, -10278, -11039, -11793,
    -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530, -18204, -18868, -19519, -20159,
    -20787, -21403, -22005, -22594, -23170, -23731, -24279, -24811, -25329, -25832, -26319, -26790,
    -27245, -27683, -28105, -28510, -28898, -29268, -29621, -29956, -30273, -30571, -30852, -31113,
    -31356, -31580, -31785, -31971, -32137, -32285, -32412, -32521, -32609, -32678, -32728, -32757,
    -32767, -32757, -32728, -32678, -32609, -32521, -32412, -32285, -32137, -31971, -31785, -31580,
    -31356, -31113, -30852, -30571, -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
    -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731, -23170, -22594, -22005, -21403,
    -20787, -20159, -19519, -18868, -18204, -17530, -16846, -16151, -15446, -14732, -14010, -13279,
    -12539, -11793, -11039, -10278, -9512, -8739, -7962, -7179, -6393, -5602, -4808, -4011,
    -3212, -2410, -1608, -804,
};

static const rep_core_v1_t *core;
static const rep_ui_service_v1_t *ui;
static const rep_audio_out_service_v1_t *audio; /* NULL without audio */
static uint32_t instance;
static rep_handle_t view;
static rep_handle_t timer;
static rep_handle_t session; /* open until its completion */
static bool playing;         /* the tune is still being written */
static uint32_t title_label;
static uint32_t play_button;
/* Tune position: the current note, the samples written of it (tone, then gap)
 * and the sine phase (a 32-bit fraction of one period). */
static uint32_t note;
static uint32_t note_sample;
static uint32_t phase;
static int16_t pcm[CHUNK_SAMPLES];

static uint32_t note_samples(uint32_t index)
{
    return (uint32_t)tune[index].duration_ms * (SAMPLE_RATE / 1000U);
}

/* Phase step per sample: frequency * 2^32 / 16000, without 64-bit division. */
static uint32_t phase_step(uint32_t frequency_hz)
{
    return frequency_hz * 268435U + frequency_hz * 456U / 1000U;
}

/* Fills up to count samples of the tune; returns how many (0 at its end). */
static uint32_t render(uint32_t count)
{
    uint32_t done = 0;
    while (done < count && note < TUNE_NOTES) {
        uint32_t tone = note_samples(note);
        if (note_sample < tone) {
            uint32_t edge = note_sample < tone - note_sample ? note_sample : tone - note_sample;
            int32_t amplitude = edge < FADE_SAMPLES ? AMPLITUDE * (int32_t)edge / (int32_t)FADE_SAMPLES : AMPLITUDE;
            pcm[done] = (int16_t)((sine[phase >> 24] * amplitude) >> 15);
            phase += phase_step(tune[note].frequency_hz);
        } else {
            pcm[done] = 0;
        }
        done++;
        note_sample++;
        if (note_sample == tone + GAP_SAMPLES) {
            note++;
            note_sample = 0;
            phase = 0;
        }
    }
    return done;
}

static void show_playing(bool shown)
{
    const char *text = shown ? "Stop" : "Graj";
    (void)ui->set_text(instance, play_button, text, 4);
    (void)ui->set(instance, play_button, REP_UI_PROP_COLOR, shown ? STOP_COLOR : BUTTON_COLOR);
}

static void stop_timer(void)
{
    if (timer != 0) {
        (void)core->handle_close(instance, timer);
        timer = 0;
    }
}

/* Stops the sound at once (handle_close has no completion). */
static void halt(void)
{
    stop_timer();
    if (session != 0) {
        (void)core->handle_close(instance, session);
        session = 0;
    }
    playing = false;
    show_playing(false);
}

/* Writes what fits now. At the tune's end, finishes: the buffer drains. */
static void feed(void)
{
    for (;;) {
        rep_audio_out_state_t state;
        state.struct_size = sizeof(state);
        if (audio->state(instance, session, &state) != REP_OK) {
            return; /* ended by the system: its completion follows */
        }
        uint32_t samples = state.writable_bytes / sizeof(int16_t);
        if (samples > CHUNK_SAMPLES) {
            samples = CHUNK_SAMPLES;
        }
        if (samples < REP_AUDIO_OUT_CHUNK_FRAMES) {
            return;
        }
        uint32_t made = render(samples);
        if (made == 0U) {
            (void)audio->finish(instance, session);
            stop_timer();
            playing = false;
            show_playing(false);
            return;
        }
        if (audio->write(instance, session, pcm, made * sizeof(int16_t)) != (int32_t)(made * sizeof(int16_t))) {
            halt(); /* state said it fits */
            return;
        }
    }
}

static void play(void)
{
    halt(); /* a previous tune may still be draining */
    note = 0;
    note_sample = 0;
    phase = 0;
    if (audio->open(instance, SAMPLE_RATE, 1, 100, &session) != REP_OK) {
        session = 0; /* busy: a system sound or another stream; stay idle */
        return;
    }
    if (core->timer_start(instance, TICK_US, 0, &timer) != REP_OK) {
        timer = 0;
        halt();
        return;
    }
    playing = true;
    show_playing(true);
    feed();
}

static int32_t create(uint16_t type, int16_t x, int16_t y, int16_t width, int16_t height, uint32_t options,
                      const char *text, uint32_t *widget)
{
    rep_ui_spec_t spec = {0};
    spec.struct_size = sizeof(spec);
    spec.type = type;
    spec.x = x;
    spec.y = y;
    spec.width = width;
    spec.height = height;
    spec.options = options;
    while (text[spec.text_length] != '\0') {
        spec.text[spec.text_length] = text[spec.text_length];
        spec.text_length++;
    }
    return ui->create(instance, view, &spec, widget);
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    const void *table = NULL;
    if (core->service_get(instance, REP_SVC_UI, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    ui = table;
    audio = core->service_get(instance, REP_SVC_AUDIO_OUT, 1, 0, &table) == REP_OK ? table : NULL;
    int32_t result = ui->view_open(instance, 0, &view);
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_LABEL, 60, 96, 240, 60, REP_UI_OPT_FONT_LARGE,
                        audio != NULL ? "D\xc5\xba" "wi\xc4\x99" "k" : "Brak d\xc5\xba" "wi\xc4\x99" "ku",
                        &title_label);
    }
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_BUTTON, 110, 196, 140, 56, 0, "Graj", &play_button);
    }
    if (result != REP_OK) {
        return result;
    }
    (void)ui->set(instance, 0, REP_UI_PROP_COLOR, 0x000000);
    (void)ui->set(instance, title_label, REP_UI_PROP_COLOR, 0xffffff);
    (void)ui->set(instance, play_button, REP_UI_PROP_COLOR, BUTTON_COLOR);
    if (audio == NULL) {
        (void)ui->set(instance, play_button, REP_UI_PROP_ENABLED, 0);
    }
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    instance = context->instance;
    if (session != 0 && event->handle == session && event->kind == REP_EVENT_COMPLETED) {
        halt(); /* drained, or revoked (suspend, a system sound) */
    } else if (timer != 0 && event->handle == timer && playing) {
        feed();
    } else if (event->handle == view && event->kind == REP_UI_EVENT_INPUT && audio != NULL) {
        rep_ui_input_event_t input;
        uint8_t *out = (uint8_t *)&input;
        for (uint32_t i = 0; i < sizeof(input); i++) {
            out[i] = event->data[i];
        }
        if (input.kind == REP_UI_INPUT_ACTIVATED && input.widget == play_button) {
            if (playing) {
                halt();
            } else {
                play();
            }
        }
    }
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    .abi = REP4_ABI,
    .struct_size = sizeof(descriptor),
    .start = start,
    .on_event = on_event,
};

const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    core = table;
    return &descriptor;
}
