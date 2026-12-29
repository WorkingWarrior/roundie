/* Stopwatch (ABI 4): a tap on the dial starts and stops; the button at the top
 * records a lap while running and resets when stopped. It sits above the time,
 * so the lap list below can grow without being covered. Elapsed time comes from
 * the monotonic clock, so wall-clock changes do not affect it. The system
 * dial's second ring lights its ticks up to the current second. A 100 ms timer
 * runs only while the stopwatch runs, and while a refused update waits for its
 * redraw. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_ui.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_UI, 1, 0, REP_UI_F_WIDGETS | REP_UI_F_ROUND, 0));

#define TICK_US 100000U
#define LAPS_SHOWN 5U
#define RING_COLOR 0xff9f0a
#define TEXT_COLOR 0xffffff
#define PAUSED_COLOR 0xff9f0a /* the time while stopped with time on it */
#define LAPS_COLOR 0x9aa5b1
#define LAP_COLOR 0xd1d5db
#define RESET_COLOR 0xff453a

static const rep_core_v1_t *core;
static const rep_ui_service_v1_t *ui;
static uint32_t instance;
static rep_handle_t view;
static rep_handle_t timer;
static uint32_t dial;
static uint32_t time_label;
static uint32_t laps_label;
static uint32_t lap_button;
/* Elapsed milliseconds (uint32: about 49 days) = base_ms, plus the time since
 * start_ms while running. */
static bool running;
static uint32_t base_ms;
static uint64_t start_ms;
static uint32_t laps;
static uint32_t last_lap_total_ms;
static uint32_t lap_ms[LAPS_SHOWN]; /* newest first */
static uint32_t shown_seconds;
static bool stale; /* an update was refused; the next tick redraws everything */
static char line[REP_UI_TEXT_MAX + 1U];

static uint32_t append(uint32_t length, const char *text)
{
    while (*text != '\0' && length < REP_UI_TEXT_MAX) {
        line[length++] = *text++;
    }
    return length;
}

static uint32_t append_number(uint32_t length, uint32_t value, bool two_digits)
{
    char digits[10];
    uint32_t count = 0;
    do {
        digits[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    if (two_digits && count == 1U) {
        digits[count++] = '0';
    }
    while (count != 0U && length < REP_UI_TEXT_MAX) {
        line[length++] = digits[--count];
    }
    return length;
}

/* MM:SS.t */
static uint32_t append_time(uint32_t length, uint32_t milliseconds)
{
    length = append_number(length, milliseconds / 60000U, true);
    length = append(length, ":");
    length = append_number(length, milliseconds / 1000U % 60U, true);
    length = append(length, ".");
    return append_number(length, milliseconds / 100U % 10U, false);
}

static uint64_t now_ms(void)
{
    uint64_t now = 0;
    (void)core->monotonic_us(instance, &now);
    return now / 1000U;
}

static uint32_t elapsed(void)
{
    if (!running) {
        return base_ms;
    }
    uint64_t now = now_ms();
    uint64_t since = now > start_ms ? now - start_ms : 0U;
    return base_ms + (uint32_t)since;
}

/* A refused command (the bounded UI queue is full) is redrawn by the timer. */
static void set(uint32_t widget, uint32_t property, int32_t value)
{
    if (ui->set(instance, widget, property, value) != REP_OK) {
        stale = true;
    }
}

static void set_text(uint32_t widget, uint32_t length)
{
    if (ui->set_text(instance, widget, line, length) != REP_OK) {
        stale = true;
    }
}

/* Time text every call; the dial only when the whole second changes. */
static void show_time(uint32_t milliseconds)
{
    set_text(time_label, append_time(0, milliseconds));
    uint32_t seconds = milliseconds / 1000U;
    if (seconds != shown_seconds) {
        shown_seconds = seconds;
        set(dial, REP_UI_PROP_VALUE, (int32_t)(seconds % 43200U));
    }
}

/* Newest lap first: "3.  00:12.4". At zero, a hint instead. */
static void show_laps(void)
{
    uint32_t length = 0;
    if (!running && base_ms == 0U) {
        length = append(0, "Dotknij, aby uruchomi\xc4\x87");
    }
    for (uint32_t i = 0; i < LAPS_SHOWN && i < laps; i++) {
        if (i != 0U) {
            length = append(length, "\n");
        }
        length = append_number(length, laps - i, false);
        length = append(length, ".  ");
        length = append_time(length, lap_ms[i]);
    }
    set_text(laps_label, length);
}

/* The lap button: Lap while running, Reset when stopped with time, disabled
 * at zero. The time turns amber while stopped with time on it. */
static void show_state(void)
{
    bool reset = !running && base_ms != 0U;
    set_text(lap_button, append(0, reset ? "Zeruj" : "Okr\xc4\x85\xc5\xbc" "enie"));
    set(lap_button, REP_UI_PROP_COLOR, reset ? RESET_COLOR : LAP_COLOR);
    set(lap_button, REP_UI_PROP_ENABLED, running || reset ? 1 : 0);
    set(time_label, REP_UI_PROP_COLOR, reset ? PAUSED_COLOR : TEXT_COLOR);
}

/* The timer runs while the stopwatch runs or a redraw is pending. */
static void update_timer(void)
{
    bool wanted = running || stale;
    if (wanted && timer == 0) {
        if (core->timer_start(instance, TICK_US, 0, &timer) != REP_OK) {
            timer = 0;
        }
    } else if (!wanted && timer != 0) {
        (void)core->handle_close(instance, timer);
        timer = 0;
    }
}

static void start_or_stop(void)
{
    bool was_zero = base_ms == 0U;
    if (running) {
        base_ms = elapsed();
        running = false;
    } else {
        start_ms = now_ms();
        running = true;
    }
    shown_seconds = UINT32_MAX;
    show_time(base_ms); /* exact on stop; the start point on start */
    if (was_zero) {
        show_laps(); /* removes the hint */
    }
    show_state();
}

static void lap_or_reset(void)
{
    if (running) {
        uint32_t total = elapsed();
        for (uint32_t i = LAPS_SHOWN - 1U; i != 0U; i--) {
            lap_ms[i] = lap_ms[i - 1U];
        }
        lap_ms[0] = total - last_lap_total_ms;
        last_lap_total_ms = total;
        laps++;
        show_laps();
        return;
    }
    base_ms = 0;
    laps = 0;
    last_lap_total_ms = 0;
    show_time(0);
    show_laps();
    show_state();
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
    int32_t result = ui->view_open(instance, 0, &view);
    /* The dial covers the face; widgets created after it stay above it, and
     * the labels pass touches through to it. */
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_CLOCK_HANDS, 0, 0, 0, 0, REP_UI_OPT_SECOND_RING | REP_UI_OPT_TAP, "", &dial);
    }
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_LABEL, 40, 136, 280, 60, REP_UI_OPT_FONT_LARGE, "00:00.0", &time_label);
    }
    if (result == REP_OK) {
        /* Five lines of 18 px; every corner stays inside the round panel. */
        result = create(REP_UI_TYPE_LABEL, 70, 204, 220, 96, 0, "", &laps_label);
    }
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_BUTTON, 110, 72, 140, 48, 0, "Okr\xc4\x85\xc5\xbc" "enie", &lap_button);
    }
    if (result != REP_OK) {
        return result;
    }
    set(0, REP_UI_PROP_COLOR, 0x000000);
    set(dial, REP_UI_PROP_COLOR, RING_COLOR);
    set(laps_label, REP_UI_PROP_COLOR, LAPS_COLOR);
    set(lap_button, REP_UI_PROP_COLOR, LAP_COLOR);
    set(lap_button, REP_UI_PROP_ENABLED, 0);
    show_laps();
    update_timer();
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    instance = context->instance;
    if (timer != 0 && event->handle == timer) {
        if (stale) {
            stale = false;
            shown_seconds = UINT32_MAX; /* resend the dial as well */
            show_time(elapsed());
            show_laps();
            show_state();
        } else if (running) {
            show_time(elapsed());
        }
    } else if (event->handle == view && event->kind == REP_UI_EVENT_INPUT) {
        rep_ui_input_event_t input;
        uint8_t *out = (uint8_t *)&input;
        for (uint32_t i = 0; i < sizeof(input); i++) {
            out[i] = event->data[i];
        }
        if (input.kind == REP_UI_INPUT_ACTIVATED && input.widget == dial) {
            start_or_stop();
        } else if (input.kind == REP_UI_INPUT_ACTIVATED && input.widget == lap_button) {
            lap_or_reset();
        }
    }
    update_timer();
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
