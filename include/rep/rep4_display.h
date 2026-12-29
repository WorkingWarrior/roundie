/* REP ABI 4 display service, major 1 (REP_SVC_DISPLAY), minor 0.
 * EXPERIMENTAL: ABI 4 is not frozen; this table may change before it is.
 *
 * Geometry and screen state (docs/device-services.md section 12.3). The
 * application draws in logical coordinates (section 6) and never learns the
 * panel, its controller or the board: describe() gives the logical size, the
 * shape and the round visible area, state() whether the screen is on.
 *
 * The screen is controlled by the system and the user: it turns off after
 * the user's timeout or from the power menu, and on with a touch or the
 * button. An application keeps running while it is off and should lower its
 * rates. It may ask for keep-on or a brightness only through power leases
 * (rep4_power.h, minor 1); their effect shows in state().
 *
 * A subscription to REP_DISPLAY_TOPIC_STATE receives REP_DISPLAY_EVENT_STATE
 * as a state event (section 9.2): the current state at once, then each
 * change of state, brightness or flags; an undelivered one is replaced and
 * marked REP_EVENT_F_COALESCED; while suspended the latest waits and comes
 * with REP_EVENT_F_GAP. At stop the handle is closed by the system. */
#ifndef REP_REP4_DISPLAY_H
#define REP_REP4_DISPLAY_H
#include "rep/rep4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Feature word 0. */
#define REP_DISPLAY_F_STATE UINT32_C(0x01)      /* state() and its events */
#define REP_DISPLAY_F_BRIGHTNESS UINT32_C(0x02) /* state().brightness is reported */
#define REP_DISPLAY_F_DIMMED UINT32_C(0x04)     /* REP_DISPLAY_DIMMED can occur */

#define REP_DISPLAY_SHAPE_RECT UINT16_C(1)
#define REP_DISPLAY_SHAPE_ROUND UINT16_C(2)

/* rep_display_info_t.formats */
#define REP_DISPLAY_FORMAT_RGB565 UINT32_C(0x01) /* on every device */

/* rep_display_info_t.flags */
#define REP_DISPLAY_INFO_EMISSIVE UINT32_C(0x01) /* dark pixels cost less energy */

typedef struct {
    uint32_t struct_size;
    uint16_t width;          /* logical pixels */
    uint16_t height;
    uint16_t shape;          /* REP_DISPLAY_SHAPE_* */
    uint16_t visible_radius; /* ROUND: from the centre, logical pixels */
    uint16_t safe_inset;     /* from each edge, the largest centred rectangle that is visible */
    uint16_t reserved;
    uint32_t formats;        /* REP_DISPLAY_FORMAT_* */
    uint32_t flags;          /* REP_DISPLAY_INFO_* */
} rep_display_info_t;

#define REP_DISPLAY_OFF UINT16_C(0)
#define REP_DISPLAY_ON UINT16_C(1)
#define REP_DISPLAY_DIMMED UINT16_C(2) /* only with REP_DISPLAY_F_DIMMED */

/* rep_display_state_t.flags and the event's flags */
#define REP_DISPLAY_KEPT_ON UINT8_C(0x01)          /* a keep-on lease of this instance holds */
#define REP_DISPLAY_LEASED_BRIGHTNESS UINT8_C(0x02) /* brightness is this instance's lease */

typedef struct {
    uint32_t struct_size;
    uint32_t revision;   /* increases with every change */
    uint16_t state;      /* REP_DISPLAY_OFF, _ON, _DIMMED */
    uint8_t brightness;  /* percent while on (F_BRIGHTNESS), else 0 */
    uint8_t flags;       /* REP_DISPLAY_KEPT_ON, _LEASED_BRIGHTNESS */
    uint32_t reserved;
    uint64_t changed_us; /* monotonic time of the last change */
} rep_display_state_t;

#define REP_DISPLAY_TOPIC_STATE UINT32_C(1)
#define REP_DISPLAY_EVENT_STATE UINT16_C(0x0100)

/* Payload of REP_DISPLAY_EVENT_STATE (payload_length 8); the event's
 * revision is the state's revision, its monotonic_us when it was posted. */
typedef struct {
    uint16_t state;
    uint8_t brightness;
    uint8_t flags;
    uint32_t reserved;
} rep_display_state_event_t;

typedef struct {
    rep_table_header_t header; /* REP_SVC_DISPLAY, major 1 */
    int32_t (*describe)(uint32_t instance, rep_display_info_t *out);
    int32_t (*state)(uint32_t instance, rep_display_state_t *out);
    /* Subscribes to `topic` (REP_DISPLAY_TOPIC_STATE); flags must be 0.
     * REP_ERR_LIMIT when no subscription or event record is free. Close the
     * handle with core handle_close. */
    int32_t (*subscribe)(uint32_t instance, uint32_t topic, uint32_t flags, rep_handle_t *out);
} rep_display_service_v1_t;

REP_STATIC_ASSERT(sizeof(rep_display_info_t) == 24, "display info");
REP_STATIC_ASSERT(sizeof(rep_display_state_t) == 24, "display state");
REP_STATIC_ASSERT(offsetof(rep_display_state_t, changed_us) == 16, "display state time");
REP_STATIC_ASSERT(sizeof(rep_display_state_event_t) == 8, "display state event");
REP_STATIC_ASSERT(sizeof(rep_display_service_v1_t) == 16 + 3 * sizeof(void *), "display v1 table");

#ifdef __cplusplus
}
#endif
#endif
