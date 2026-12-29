/* ABI 4 power leases (components/roundie_elf/power4_lease.c) and display
 * state (display4_state.c): admission, grant and cap, user revocation,
 * battery policy, effects, geometry and change detection. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/display4_state.h"
#include "../components/roundie_elf/power4_lease.h"

#define ALL (REP_POWER_F_LEASE_KEEP_SCREEN_ON | REP_POWER_F_LEASE_BRIGHTNESS)
#define KEEP REP_POWER_LEASE_KEEP_SCREEN_ON
#define BRIGHT REP_POWER_LEASE_BRIGHTNESS
#define S INT64_C(1000000)

static void test_admit(void)
{
    rep4_leases_t leases;
    memset(&leases, 0, sizeof(leases));
    assert(rep4_lease_admit(&leases, 7, 0, 0, ALL, 0) == REP_ERR_INVALID);
    assert(rep4_lease_admit(&leases, 7, 3, 0, ALL, 0) == REP_ERR_INVALID);
    assert(rep4_lease_admit(&leases, 7, KEEP, 1, ALL, 0) == REP_ERR_INVALID);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 0, ALL, 0) == REP_ERR_INVALID);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 101, ALL, 0) == REP_ERR_INVALID);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 100, ALL, 0) == REP_OK);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 1, ALL, 0) == REP_OK);
    assert(rep4_lease_admit(&leases, 7, KEEP, 0, REP_POWER_F_LEASE_BRIGHTNESS, 0) == REP_ERR_UNSUPPORTED);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 50, REP_POWER_F_LEASE_KEEP_SCREEN_ON, 0) == REP_ERR_UNSUPPORTED);
    assert(rep4_lease_admit(&leases, 7, KEEP, 0, ALL, 0) == REP_OK);
    rep4_lease_grant(&leases, 7, KEEP, 0, 11, 0x101, 0);
    assert(rep4_lease_admit(&leases, 7, KEEP, 0, ALL, 0) == REP_ERR_BUSY);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 40, ALL, 0) == REP_OK);
    /* Battery: CRITICAL refuses both, LOW on battery refuses keep-on only. */
    rep4_lease_clear(&leases, 0);
    assert(rep4_lease_admit(&leases, 7, KEEP, 0, ALL, REP_POWER_CRITICAL | REP_POWER_LOW) == REP_ERR_UNAVAILABLE);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 40, ALL, REP_POWER_CRITICAL) == REP_ERR_UNAVAILABLE);
    assert(rep4_lease_admit(&leases, 7, KEEP, 0, ALL, REP_POWER_LOW) == REP_ERR_UNAVAILABLE);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 40, ALL, REP_POWER_LOW) == REP_OK);
    assert(rep4_lease_admit(&leases, 7, KEEP, 0, ALL, REP_POWER_LOW | REP_POWER_CHARGING) == REP_OK);
}

static void test_grant_renew_cap(void)
{
    rep4_leases_t leases;
    memset(&leases, 0, sizeof(leases));
    rep4_lease_end_t ends[REP4_LEASE_KINDS];
    rep4_lease_grant(&leases, 7, KEEP, 0, 11, 0x101, 10 * S);
    assert(rep4_lease_deadline(&leases, 0) == 10 * S + (int64_t)REP_POWER_LEASE_GRANT_US);
    assert(rep4_lease_due(&leases, 129 * S, 0, ends) == 0);
    assert(rep4_lease_renew(&leases, 7, 0x101, 100 * S) == REP_OK);
    assert(rep4_lease_renew(&leases, 8, 0x101, 100 * S) == REP_ERR_STALE);
    assert(rep4_lease_renew(&leases, 7, 0x102, 100 * S) == REP_ERR_STALE);
    assert(rep4_lease_renew(&leases, 7, 0, 100 * S) == REP_ERR_STALE);
    assert(rep4_lease_due(&leases, 219 * S, 0, ends) == 0);
    assert(rep4_lease_due(&leases, 220 * S, 0, ends) == 1);
    assert(ends[0].index == 0 && ends[0].status == REP_ERR_TIMEOUT && ends[0].reason == REP_POWER_LEASE_EXPIRED);
    /* Renewing every minute stops at the cap: 10 min after the acquisition. */
    for (int64_t t = 160; t <= 600; t += 60) {
        assert(rep4_lease_renew(&leases, 7, 0x101, t * S) == REP_OK);
    }
    assert(rep4_lease_deadline(&leases, 0) == 10 * S + (int64_t)REP_POWER_LEASE_CAP_US);
    assert(rep4_lease_due(&leases, 609 * S, 0, ends) == 0);
    assert(rep4_lease_due(&leases, 610 * S, 0, ends) == 1);
    /* User input restarts the cap. */
    rep4_lease_input(&leases, 500 * S);
    /* The last renewal was at 580 s. */
    assert(rep4_lease_deadline(&leases, 0) == 580 * S + (int64_t)REP_POWER_LEASE_GRANT_US);
    assert(rep4_lease_due(&leases, 610 * S, 0, ends) == 0);
    /* Input before the acquisition does not extend the cap. */
    memset(&leases, 0, sizeof(leases));
    rep4_lease_input(&leases, 5 * S);
    rep4_lease_grant(&leases, 7, BRIGHT, 50, 12, 0x201, 100 * S);
    for (int64_t t = 160; t <= 700; t += 60) {
        (void)rep4_lease_renew(&leases, 7, 0x201, t * S);
    }
    assert(rep4_lease_deadline(&leases, 1) == 100 * S + (int64_t)REP_POWER_LEASE_CAP_US);
    rep4_lease_clear(&leases, 1);
    assert(rep4_lease_due(&leases, 10000 * S, 0, ends) == 0);
    assert(rep4_lease_renew(&leases, 7, 0x201, 1) == REP_ERR_STALE);
}

static void test_user(void)
{
    rep4_leases_t leases;
    memset(&leases, 0, sizeof(leases));
    rep4_lease_end_t ends[REP4_LEASE_KINDS];
    rep4_lease_begin(&leases, 7);
    rep4_lease_grant(&leases, 7, KEEP, 0, 11, 0x101, 0);
    rep4_lease_grant(&leases, 7, BRIGHT, 80, 12, 0x201, 0);
    /* The first sample of the user's level is not a change. */
    assert(rep4_lease_user_brightness(&leases, 60, ends) == 0);
    assert(rep4_lease_user_brightness(&leases, 60, ends) == 0);
    assert(rep4_lease_user(&leases, 1U << KEEP, ends) == 1);
    assert(ends[0].index == 0 && ends[0].status == REP_ERR_UNAVAILABLE && ends[0].reason == REP_POWER_LEASE_USER);
    rep4_lease_clear(&leases, 0);
    assert(rep4_lease_admit(&leases, 7, KEEP, 0, ALL, 0) == REP_ERR_DENIED);
    assert(rep4_lease_user_brightness(&leases, 100, ends) == 1);
    assert(ends[0].index == 1 && ends[0].reason == REP_POWER_LEASE_USER);
    rep4_lease_clear(&leases, 1);
    assert(rep4_lease_admit(&leases, 7, BRIGHT, 30, ALL, 0) == REP_ERR_DENIED);
    /* A user change with nothing held still denies for the instance. */
    assert(rep4_lease_user_brightness(&leases, 30, ends) == 0);
    /* The next instance starts clean. */
    rep4_lease_begin(&leases, 8);
    assert(rep4_lease_admit(&leases, 8, KEEP, 0, ALL, 0) == REP_OK);
    assert(rep4_lease_admit(&leases, 8, BRIGHT, 30, ALL, 0) == REP_OK);
    rep4_lease_begin(&leases, 9);
    assert(rep4_lease_user(&leases, 1U << BRIGHT, ends) == 0);
    assert(rep4_lease_admit(&leases, 9, BRIGHT, 30, ALL, 0) == REP_ERR_DENIED);
    assert(rep4_lease_admit(&leases, 9, KEEP, 0, ALL, 0) == REP_OK);
}

static void test_battery_and_all(void)
{
    rep4_leases_t leases;
    memset(&leases, 0, sizeof(leases));
    rep4_lease_end_t ends[REP4_LEASE_KINDS];
    rep4_lease_grant(&leases, 7, KEEP, 0, 11, 0x101, 0);
    rep4_lease_grant(&leases, 7, BRIGHT, 80, 12, 0x201, 0);
    assert(rep4_lease_due(&leases, S, REP_POWER_LOW | REP_POWER_CHARGING, ends) == 0);
    assert(rep4_lease_due(&leases, S, REP_POWER_LOW, ends) == 1);
    assert(ends[0].index == 0 && ends[0].reason == REP_POWER_LEASE_BATTERY && ends[0].status == REP_ERR_UNAVAILABLE);
    assert(rep4_lease_due(&leases, S, REP_POWER_CRITICAL, ends) == 2);
    assert(ends[1].index == 1 && ends[1].reason == REP_POWER_LEASE_BATTERY);
    assert(rep4_lease_all(&leases, REP_ERR_STOPPING, REP_POWER_LEASE_STOPPED, ends) == 2);
    assert(ends[0].status == REP_ERR_STOPPING && ends[1].reason == REP_POWER_LEASE_STOPPED);
    rep4_lease_clear(&leases, 0);
    assert(rep4_lease_all(&leases, REP_ERR_UNAVAILABLE, REP_POWER_LEASE_SUSPENDED, ends) == 1 && ends[0].index == 1);
    rep_power_lease_end_t payload;
    memset(&payload, 0xA5, sizeof(payload));
    rep4_lease_end_payload(1, REP_POWER_LEASE_SUSPENDED, &payload);
    assert(payload.kind == BRIGHT && payload.reason == REP_POWER_LEASE_SUSPENDED && payload.reserved == 0);
}

static void test_effects(void)
{
    rep4_leases_t leases;
    memset(&leases, 0, sizeof(leases));
    rep4_lease_effects_t effects;
    memset(&effects, 0xA5, sizeof(effects));
    rep4_lease_effects(&leases, 0, 60, &effects);
    assert(!effects.keep_on && !effects.brightness_set && effects.brightness == 0);
    rep4_lease_grant(&leases, 7, KEEP, 0, 11, 0x101, 0);
    rep4_lease_grant(&leases, 7, BRIGHT, 90, 12, 0x201, 0);
    rep4_lease_effects(&leases, 0, 60, &effects);
    assert(effects.keep_on && effects.brightness_set && effects.brightness == 90);
    /* Low on battery: dim yes, brighten no. */
    rep4_lease_effects(&leases, REP_POWER_LOW, 60, &effects);
    assert(effects.brightness == 60);
    rep4_lease_effects(&leases, REP_POWER_LOW | REP_POWER_CHARGING, 60, &effects);
    assert(effects.brightness == 90);
    leases.leases[1].value = 20;
    rep4_lease_effects(&leases, REP_POWER_LOW, 60, &effects);
    assert(effects.brightness == 20);
}

static void test_display(void)
{
    rep_display_info_t info;
    memset(&info, 0xA5, sizeof(info));
    rep4_display_info(360, 360, true, false, &info);
    assert(info.struct_size == sizeof(info) && info.width == 360 && info.height == 360);
    assert(info.shape == REP_DISPLAY_SHAPE_ROUND && info.visible_radius == 180);
    /* 127 is the largest half side with 2 * 127^2 <= 180^2. */
    assert(info.safe_inset == 53 && info.reserved == 0);
    assert(info.formats == REP_DISPLAY_FORMAT_RGB565 && info.flags == 0);
    /* r = 100: 2 * 70^2 <= 100^2 < 2 * 71^2. */
    rep4_display_info(200, 240, true, false, &info);
    assert(info.visible_radius == 100 && info.safe_inset == 30);
    rep4_display_info(320, 240, false, true, &info);
    assert(info.shape == REP_DISPLAY_SHAPE_RECT && info.visible_radius == 0 && info.safe_inset == 0);
    assert(info.flags == REP_DISPLAY_INFO_EMISSIVE);

    rep4_display_t display;
    memset(&display, 0, sizeof(display));
    /* The first report is a change even when it is all zeros. */
    assert(rep4_display_set(&display, REP_DISPLAY_OFF, 0, 0, 3) && display.known && display.state.revision == 1);
    memset(&display, 0, sizeof(display));
    assert(rep4_display_set(&display, REP_DISPLAY_ON, 60, 0, 5));
    assert(display.known && display.state.revision == 1 && display.state.brightness == 60);
    assert(display.state.changed_us == 5 && display.state.struct_size == sizeof(display.state));
    assert(!rep4_display_set(&display, REP_DISPLAY_ON, 60, 0, 6) && display.state.changed_us == 5);
    assert(rep4_display_set(&display, REP_DISPLAY_ON, 61, 0, 7) && display.state.revision == 2);
    assert(rep4_display_set(&display, REP_DISPLAY_ON, 61, REP_DISPLAY_KEPT_ON, 8) && display.state.revision == 3);
    /* Off: no brightness, and a brightness change while off is not a change. */
    assert(rep4_display_set(&display, REP_DISPLAY_OFF, 61, REP_DISPLAY_KEPT_ON, 9));
    assert(display.state.brightness == 0 && display.state.revision == 4);
    assert(!rep4_display_set(&display, REP_DISPLAY_OFF, 30, REP_DISPLAY_KEPT_ON, 10));

    rep_event_v4_t event;
    memset(&event, 0xA5, sizeof(event));
    rep4_display_event(&display.state, 77, &event);
    assert(event.service == REP_SVC_DISPLAY && event.kind == REP_DISPLAY_EVENT_STATE);
    assert(event.handle == 0 && event.flags == 0 && event.status == 0 && event.dropped == 0);
    assert(event.revision == 4 && event.monotonic_us == 77);
    assert(event.payload_length == sizeof(rep_display_state_event_t));
    rep_display_state_event_t payload;
    memcpy(&payload, event.data, sizeof(payload));
    assert(payload.state == REP_DISPLAY_OFF && payload.brightness == 0 && payload.flags == REP_DISPLAY_KEPT_ON);
    assert(payload.reserved == 0);
    for (unsigned i = sizeof(payload); i < REP_EVENT_DATA_SIZE; i++) {
        assert(event.data[i] == 0);
    }
}

int main(void)
{
    test_admit();
    test_grant_renew_cap();
    test_user();
    test_battery_and_all();
    test_effects();
    test_display();
    puts("rep4 lease and display: OK");
    return 0;
}
