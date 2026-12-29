/* Pure state of the ABI 4 display service (section 12.3). */
#include <string.h>
#include "display4_state.h"

void rep4_display_info(uint16_t width, uint16_t height, bool round, bool emissive, rep_display_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->width = width;
    out->height = height;
    out->formats = REP_DISPLAY_FORMAT_RGB565;
    if (emissive) {
        out->flags |= REP_DISPLAY_INFO_EMISSIVE;
    }
    if (!round) {
        out->shape = REP_DISPLAY_SHAPE_RECT;
        return;
    }
    uint32_t radius = (uint32_t)(width < height ? width : height) / 2U;
    /* Half side of the inscribed square: the largest s with 2 s^2 <= r^2. */
    uint32_t half = 0;
    while (2U * (half + 1U) * (half + 1U) <= radius * radius) {
        half++;
    }
    out->shape = REP_DISPLAY_SHAPE_ROUND;
    out->visible_radius = (uint16_t)radius;
    out->safe_inset = (uint16_t)(radius - half);
}

bool rep4_display_set(rep4_display_t *display, uint16_t state, uint8_t brightness, uint8_t flags, int64_t now_us)
{
    if (state == REP_DISPLAY_OFF) {
        brightness = 0;
    }
    rep_display_state_t *current = &display->state;
    if (display->known && current->state == state && current->brightness == brightness && current->flags == flags) {
        return false;
    }
    display->known = true;
    display->revision++;
    memset(current, 0, sizeof(*current));
    current->struct_size = sizeof(*current);
    current->revision = display->revision;
    current->state = state;
    current->brightness = brightness;
    current->flags = flags;
    current->changed_us = (uint64_t)now_us;
    return true;
}

void rep4_display_event(const rep_display_state_t *state, uint64_t posted_us, rep_event_v4_t *event)
{
    rep_display_state_event_t payload;
    memset(&payload, 0, sizeof(payload));
    payload.state = state->state;
    payload.brightness = state->brightness;
    payload.flags = state->flags;
    memset(event, 0, sizeof(*event));
    event->service = REP_SVC_DISPLAY;
    event->kind = REP_DISPLAY_EVENT_STATE;
    event->revision = state->revision;
    event->monotonic_us = posted_us;
    event->payload_length = sizeof(payload);
    memcpy(event->data, &payload, sizeof(payload));
}
