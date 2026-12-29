#pragma once
/* Pure state of the ABI 4 display service (docs/device-services.md section
 * 12.3, rep/rep4_display.h): geometry and change detection. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_display.h"

typedef struct {
    bool known;                /* the GUI reported a state */
    uint32_t revision;
    rep_display_state_t state;
} rep4_display_t;

/* Logical geometry: size, shape, visible radius and the safe inset (the
 * largest centred square inside the circle, for a round screen). */
void rep4_display_info(uint16_t width, uint16_t height, bool round, bool emissive, rep_display_info_t *out);
/* Records the screen as the GUI applies it; true when anything changed (a
 * new revision). brightness is reported only while on. */
bool rep4_display_set(rep4_display_t *display, uint16_t state, uint8_t brightness, uint8_t flags, int64_t now_us);
void rep4_display_event(const rep_display_state_t *state, uint64_t posted_us, rep_event_v4_t *event);
