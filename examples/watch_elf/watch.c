/* Watch face (ABI 4): analog dial with hands, large digital time and date,
 * from the time service once a second. A long press on the dial cycles the
 * themes; the theme is kept in the private file "theme". The theme saved by
 * the ABI 3 watch is read from "abi3.bin" when there is no "theme" yet. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep/rep4_storage.h"
#include "rep/rep4_time.h"
#include "rep/rep4_ui.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_REQUIRE(REP_SVC_UI, 1, 0, REP_UI_F_WIDGETS | REP_UI_F_ROUND, 0),
              REP4_REQUIRE(REP_SVC_TIME, 1, 0, 0, 0),
              REP4_USE(REP_SVC_STORAGE, 1, 0));

#define THEME_COUNT 3U
#define TICK_US 1000000U
#define SETTINGS_BYTES 2U /* format version 1, then the theme index */

typedef struct {
    uint32_t background;
    uint32_t accent;
    uint32_t text;
} theme_t;

/* Terminal green, blue, amber. */
static const theme_t themes[THEME_COUNT] = {
    {0x021a0c, 0x1aff80, 0x1aff80},
    {0x0b1220, 0x3d9cff, 0xffffff},
    {0x000000, 0xffb000, 0xffd480},
};
/* Polish abbreviations in UTF-8; weekday 0 is Sunday. */
static const char *const weekdays[7] = {"ND", "PN", "WT", "\xc5\x9aR", "CZW", "PT", "SOB"};
static const char *const months[12] = {
    "STY", "LUT", "MAR", "KWI", "MAJ", "CZE", "LIP", "SIE", "WRZ", "PA\xc5\xb9", "LIS", "GRU",
};

static const rep_core_v1_t *core;
static const rep_ui_service_v1_t *ui;
static const rep_time_service_v1_t *clock_service;
static const rep_storage_service_v1_t *storage; /* NULL without app storage */
static uint32_t instance;
static rep_handle_t view;
static rep_handle_t tick;
static rep_handle_t read_operation;
static rep_handle_t write_operation;
static bool reading_old;
static bool chosen; /* the user changed the theme: a late read does not undo it */
static uint32_t hands;
static uint32_t date_label;
static uint32_t time_label;
static uint32_t theme;
static uint32_t shown_minute;
static uint32_t shown_days;
static bool recolor; /* a colour change was refused (queue full): retry */
static uint8_t settings[SETTINGS_BYTES];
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

/* Proleptic Gregorian date of `days` since 1970-01-01. */
static void civil(uint32_t days, uint32_t *month, uint32_t *day, uint32_t *weekday)
{
    uint32_t z = days + 719468U;
    uint32_t day_of_era = z % 146097U;
    uint32_t year_of_era = (day_of_era - day_of_era / 1460U + day_of_era / 36524U - day_of_era / 146096U) / 365U;
    uint32_t day_of_year = day_of_era - (365U * year_of_era + year_of_era / 4U - year_of_era / 100U);
    uint32_t shifted_month = (5U * day_of_year + 2U) / 153U;
    *day = day_of_year - (153U * shifted_month + 2U) / 5U + 1U;
    *month = shifted_month < 10U ? shifted_month + 3U : shifted_month - 9U;
    *weekday = (days + 4U) % 7U;
}

static void apply_theme(void)
{
    const theme_t *colors = &themes[theme];
    bool done = ui->set(instance, 0, REP_UI_PROP_COLOR, (int32_t)colors->background) == REP_OK;
    done = ui->set(instance, hands, REP_UI_PROP_COLOR, (int32_t)colors->accent) == REP_OK && done;
    done = ui->set(instance, date_label, REP_UI_PROP_COLOR, (int32_t)colors->text) == REP_OK && done;
    done = ui->set(instance, time_label, REP_UI_PROP_COLOR, (int32_t)colors->text) == REP_OK && done;
    recolor = !done;
}

/* What the queue refuses is sent again at the next tick. */
static void refresh(void)
{
    if (recolor) {
        apply_theme();
    }
    rep_time_t now;
    now.struct_size = sizeof(now);
    if (clock_service->now(instance, &now) != REP_OK) {
        return; /* no trusted time: the face keeps what it shows */
    }
    uint32_t seconds = now.ms_of_day / 1000U;
    if (seconds >= 86400U) {
        seconds = 86399U; /* leap second */
    }
    (void)ui->set(instance, hands, REP_UI_PROP_VALUE, (int32_t)(seconds % 43200U));
    uint32_t minute = seconds / 60U;
    if (minute != shown_minute) {
        uint32_t length = append_number(0, minute / 60U, true);
        length = append(length, ":");
        length = append_number(length, minute % 60U, true);
        if (ui->set_text(instance, time_label, line, length) == REP_OK) {
            shown_minute = minute;
        }
    }
    if (now.days != shown_days) {
        uint32_t month;
        uint32_t day;
        uint32_t weekday;
        civil(now.days, &month, &day, &weekday);
        uint32_t length = append(0, weekdays[weekday]);
        length = append(length, " ");
        length = append_number(length, day, false);
        length = append(length, " ");
        length = append(length, months[month - 1U]);
        if (ui->set_text(instance, date_label, line, length) == REP_OK) {
            shown_days = now.days;
        }
    }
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

static void read_settings(const char *name)
{
    if (storage->read(instance, name, 0, SETTINGS_BYTES, &read_operation) != REP_OK) {
        read_operation = 0;
    }
}

static void read_done(const rep_event_v4_t *event)
{
    uint32_t length = 0;
    bool valid = event->status == REP_OK &&
                 storage->result(instance, read_operation, 0, settings, sizeof(settings), &length) == REP_OK &&
                 length == SETTINGS_BYTES && settings[0] == 1U && settings[1] < THEME_COUNT;
    (void)core->handle_close(instance, read_operation);
    read_operation = 0;
    if (valid && !chosen) {
        theme = settings[1];
        apply_theme();
    } else if (!valid && !reading_old && !chosen) {
        reading_old = true;
        read_settings("abi3.bin");
    }
}

static int32_t start(const rep_context_v4_t *context)
{
    instance = context->instance;
    const void *table = NULL;
    if (core->service_get(instance, REP_SVC_UI, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    ui = table;
    if (core->service_get(instance, REP_SVC_TIME, 1, 0, &table) != REP_OK) {
        return REP_ERR_UNAVAILABLE;
    }
    clock_service = table;
    storage = core->service_get(instance, REP_SVC_STORAGE, 1, 0, &table) == REP_OK ? table : NULL;
    shown_minute = UINT32_MAX;
    shown_days = UINT32_MAX;
    int32_t result = ui->view_open(instance, 0, &view);
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_CLOCK_HANDS, 0, 0, 0, 0, REP_UI_OPT_LONG_PRESS, "", &hands);
    }
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_LABEL, 70, 100, 220, 36, REP_UI_OPT_FONT_MEDIUM, "Ustaw czas", &date_label);
    }
    if (result == REP_OK) {
        result = create(REP_UI_TYPE_LABEL, 60, 204, 240, 60, REP_UI_OPT_FONT_LARGE, "--:--", &time_label);
    }
    if (result != REP_OK) {
        return result;
    }
    apply_theme();
    if (storage != NULL) {
        read_settings("theme");
    }
    refresh();
    return core->timer_start(instance, TICK_US, 0, &tick);
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    instance = context->instance;
    if (event->kind == REP_EVENT_COMPLETED) {
        if (read_operation != 0 && event->handle == read_operation) {
            read_done(event);
        } else if (write_operation != 0 && event->handle == write_operation) {
            (void)core->handle_close(instance, write_operation);
            write_operation = 0;
        }
        return REP_OK;
    }
    if (event->handle == tick) {
        refresh();
        return REP_OK;
    }
    if (event->handle == view && event->kind == REP_UI_EVENT_INPUT) {
        rep_ui_input_event_t input;
        uint8_t *out = (uint8_t *)&input;
        for (uint32_t i = 0; i < sizeof(input); i++) {
            out[i] = event->data[i];
        }
        if (input.widget == hands && input.kind == REP_UI_INPUT_ACTIVATED) { /* long press */
            theme = (theme + 1U) % THEME_COUNT;
            chosen = true;
            apply_theme();
            settings[0] = 1U;
            settings[1] = (uint8_t)theme;
            if (storage != NULL && write_operation == 0 &&
                storage->write(instance, "theme", settings, sizeof(settings), &write_operation) != REP_OK) {
                write_operation = 0;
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
