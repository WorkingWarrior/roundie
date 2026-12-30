/* ABI 4 core v1 runtime state (components/roundie_elf/rep4_core.c):
 * negotiation and launch checks (section 3.3, 3.5), timers as handles with
 * coalesced ticks, suspend and resume (section 8.3), and the handle and event
 * part of teardown (section 8.4 steps 1 and 3). Host unit test, ASan/UBSan. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/rep4_core.h"

static const int core_table = 1;
static const int time_table = 2;
static const int mic_table = 3;
static const int motion_table = 4;
static const int display_table = 5;
static const int storage_v1_table = 6;
static const int storage_v2_table = 7;

static const rep4_service_t services[] = {
    {REP_SVC_CORE, 1, 0, REP_SVC_PRESENT, 0, 0, 0, {0, 0}, &core_table},
    {REP_SVC_TIME, 1, 2, REP_SVC_PRESENT, 0, 0, 0, {0x3, 0}, &time_table},
    {REP_SVC_AUDIO_IN, 1, 0, REP_SVC_PRESENT, 0, 0, REP_PERMISSION_MIC, {0, 0}, &mic_table},
    {REP_SVC_MOTION, 1, 0, REP_SVC_UNAVAILABLE, 7, 0, 0, {0, 0}, &motion_table},
    {REP_SVC_DISPLAY, 2, 0, REP_SVC_PRESENT, 0, 0, 0, {0, 0}, &display_table},
    {REP_SVC_STORAGE, 1, 4, REP_SVC_PRESENT, 0, 0, 0, {0, 0}, &storage_v1_table},
    {REP_SVC_STORAGE, 2, 0, REP_SVC_PRESENT, 0, 0, 0, {0, 0}, &storage_v2_table},
};

static rep4_core_t core;
static bool detached; /* rep4_core_op_begin output */

/* Deliberately not the firmware defaults: nothing may hard-code them. */
#define TEST_TIMER_QUOTA 5U
#define TEST_MIN_PERIOD_US 20000U

static void boot(void)
{
    uint32_t seeds[REP4_HANDLE_SLOTS];
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        seeds[i] = 0x1234U + i * 977U;
    }
    rep_limits_t limits = {
        .callback_budget_us = 70000,
        .timer_min_period_us = TEST_MIN_PERIOD_US,
        .timer_quota = TEST_TIMER_QUOTA,
        .heap_quota_bytes = 2048,
        .alloc_alignment = 8,
    };
    rep4_core_init(&core, services, sizeof(services) / sizeof(services[0]), seeds, &limits);
}

static rep4_service_decl_t range(uint16_t service, uint8_t major_min, uint8_t major_max, uint16_t min_minor,
                                 uint16_t flags, uint32_t features)
{
    rep4_service_decl_t result = {service, major_min, major_max, min_minor, flags, {features, 0}};
    return result;
}

static rep4_service_decl_t declaration(uint16_t service, uint8_t major, uint16_t min_minor, uint16_t flags,
                                       uint32_t features)
{
    return range(service, major, major, min_minor, flags, features);
}

static roundie_elf_manifest_t manifest_with(uint32_t permissions, uint32_t count, const rep4_service_decl_t *decls)
{
    roundie_elf_manifest_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    manifest.permissions = permissions;
    manifest.count = count;
    memcpy(manifest.services, decls, count * sizeof(*decls));
    return manifest;
}

static roundie_elf_manifest_t default_manifest(void)
{
    const rep4_service_decl_t decls[] = {
        declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        declaration(REP_SVC_AUDIO_IN, 1, 0, 0, 0),
        declaration(REP_SVC_MOTION, 1, 0, 0, 0),
        declaration(REP_SVC_TIME, 1, 1, REP4_DECL_REQUIRED, 0x1),
    };
    return manifest_with(0, 4, decls);
}

static int32_t get(uint32_t service, uint32_t major, uint32_t min_minor, const void **table)
{
    return rep4_core_service_get(&core, service, major, min_minor, table);
}

static void test_manifest_check(void)
{
    boot();
    uint32_t failed = 99;
    roundie_elf_manifest_t manifest = default_manifest();
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_OK && failed == 0);
    /* Each REQUIRED shortfall fails the launch with the declaration named. */
    const rep4_service_decl_t minor_too_new[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        declaration(REP_SVC_TIME, 1, 3, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 2, minor_too_new);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_ERR_UNSUPPORTED && failed == REP_SVC_TIME);
    const rep4_service_decl_t feature_missing[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        declaration(REP_SVC_TIME, 1, 0, REP4_DECL_REQUIRED, 0x4)};
    manifest = manifest_with(0, 2, feature_missing);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_ERR_UNSUPPORTED && failed == REP_SVC_TIME);
    const rep4_service_decl_t wrong_major[] = {declaration(REP_SVC_CORE, 2, 0, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 1, wrong_major);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_ERR_UNSUPPORTED && failed == REP_SVC_CORE);
    const rep4_service_decl_t mic_required[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        declaration(REP_SVC_AUDIO_IN, 1, 0, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 2, mic_required);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_ERR_DENIED && failed == REP_SVC_AUDIO_IN);
    manifest = manifest_with(REP_PERMISSION_MIC, 2, mic_required);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_OK);
    /* An optional use of an absent service and a required unavailable one launch. */
    const rep4_service_decl_t tolerated[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        declaration(REP_SVC_DRAW, 1, 0, 0, 0), declaration(REP_SVC_MOTION, 1, 0, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 3, tolerated);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_OK);

    /* Major ranges (D2): any offered major of the range launches. min_minor
     * and features bind major_min only; a newer major is taken at minor 0. */
    const rep4_service_decl_t newer_major[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        range(REP_SVC_DISPLAY, 1, 2, 5, REP4_DECL_REQUIRED, 0x1),
        range(REP_SVC_STORAGE, 1, 2, 9, REP4_DECL_REQUIRED, 0x1)};
    manifest = manifest_with(0, 3, newer_major);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_OK);
    /* Offered majors only outside the range (below, above): refused. */
    const rep4_service_decl_t above[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        range(REP_SVC_DISPLAY, 3, 4, 0, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 2, above);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_ERR_UNSUPPORTED && failed == REP_SVC_DISPLAY);
    const rep4_service_decl_t below[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        range(REP_SVC_STORAGE, 1, 1, 9, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 2, below);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_ERR_UNSUPPORTED && failed == REP_SVC_STORAGE);
    const rep4_service_decl_t mic_range[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        range(REP_SVC_AUDIO_IN, 1, 3, 0, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 2, mic_range);
    assert(rep4_core_check_manifest(&core, &manifest, &failed) == REP_ERR_DENIED && failed == REP_SVC_AUDIO_IN);
}

static void test_service_get(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    const void *table = &core;
    assert(get(REP_SVC_CORE, 1, 0, &table) == REP_OK && table == &core_table);
    assert(get(REP_SVC_TIME, 1, 2, &table) == REP_OK && table == &time_table);
    /* UNSUPPORTED: newer minor, other major, absent service; table cleared. */
    assert(get(REP_SVC_TIME, 1, 3, &table) == REP_ERR_UNSUPPORTED && table == NULL);
    assert(get(REP_SVC_TIME, 2, 0, &table) == REP_ERR_UNSUPPORTED);
    assert(get(REP_SVC_DRAW, 1, 0, &table) == REP_ERR_UNSUPPORTED);
    /* DENIED: undeclared, declared for another major, permission not held. */
    assert(get(REP_SVC_DISPLAY, 2, 0, &table) == REP_ERR_DENIED);
    assert(get(REP_SVC_AUDIO_IN, 1, 0, &table) == REP_ERR_DENIED);
    /* UNAVAILABLE: declared, permitted, implemented, not usable now. */
    assert(get(REP_SVC_MOTION, 1, 0, &table) == REP_ERR_UNAVAILABLE && table == NULL);
    /* Precedence: UNSUPPORTED before DENIED before UNAVAILABLE. */
    assert(get(REP_SVC_DISPLAY, 1, 0, &table) == REP_ERR_UNSUPPORTED);
    assert(get(REP_SVC_MOTION, 1, 1, &table) == REP_ERR_UNSUPPORTED);
    const rep4_service_decl_t decls[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0)};
    manifest = manifest_with(0, 1, decls);
    rep4_core_begin(&core, 2, &manifest);
    assert(get(REP_SVC_MOTION, 1, 0, &table) == REP_ERR_DENIED);
    const rep4_service_decl_t with_mic[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        declaration(REP_SVC_AUDIO_IN, 1, 0, 0, 0)};
    manifest = manifest_with(REP_PERMISSION_MIC, 2, with_mic);
    rep4_core_begin(&core, 3, &manifest);
    assert(get(REP_SVC_AUDIO_IN, 1, 0, &table) == REP_OK && table == &mic_table);
    /* A declaration grants the declared major only. */
    const rep4_service_decl_t storage_v1[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        declaration(REP_SVC_STORAGE, 1, 0, 0, 0)};
    manifest = manifest_with(0, 2, storage_v1);
    rep4_core_begin(&core, 4, &manifest);
    assert(get(REP_SVC_STORAGE, 1, 4, &table) == REP_OK && table == &storage_v1_table);
    assert(get(REP_SVC_STORAGE, 2, 0, &table) == REP_ERR_DENIED && table == NULL);
    rep_service_info_t info;
    rep4_core_service_info(&core, REP_SVC_STORAGE, &info);
    assert(info.major_min == 1 && info.major_max == 2 && info.minor_of_max == 0);
    /* A range grants each of its majors and nothing outside it. */
    const rep4_service_decl_t storage_both[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        range(REP_SVC_STORAGE, 1, 2, 0, 0, 0)};
    manifest = manifest_with(0, 2, storage_both);
    rep4_core_begin(&core, 5, &manifest);
    assert(get(REP_SVC_STORAGE, 1, 4, &table) == REP_OK && table == &storage_v1_table);
    assert(get(REP_SVC_STORAGE, 2, 0, &table) == REP_OK && table == &storage_v2_table);
    const rep4_service_decl_t storage_v2[] = {declaration(REP_SVC_CORE, 1, 0, REP4_DECL_REQUIRED, 0),
        range(REP_SVC_STORAGE, 2, 2, 0, 0, 0)};
    manifest = manifest_with(0, 2, storage_v2);
    rep4_core_begin(&core, 6, &manifest);
    assert(get(REP_SVC_STORAGE, 1, 0, &table) == REP_ERR_DENIED && table == NULL);
    assert(get(REP_SVC_STORAGE, 2, 0, &table) == REP_OK && table == &storage_v2_table);
}

static void test_service_info_and_limits(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_service_info_t info;
    rep4_core_service_info(&core, REP_SVC_TIME, &info);
    assert(info.struct_size == sizeof(info) && info.service == REP_SVC_TIME && info.state == REP_SVC_PRESENT);
    assert(info.major_min == 1 && info.major_max == 1 && info.minor_of_max == 2);
    assert(info.permission == REP_PERM_NOT_REQUIRED && info.features[0] == 0x3 && info.reserved == 0);
    rep4_core_service_info(&core, REP_SVC_MOTION, &info);
    assert(info.state == REP_SVC_UNAVAILABLE && info.reason == 7);
    rep4_core_service_info(&core, REP_SVC_AUDIO_IN, &info);
    assert(info.permission == REP_PERM_NOT_DECLARED);
    rep4_core_service_info(&core, REP_SVC_DISPLAY, &info);
    assert(info.major_min == 2 && info.major_max == 2 && info.permission == REP_PERM_NOT_DECLARED);
    rep4_core_service_info(&core, REP_SVC_DRAW, &info);
    assert(info.state == REP_SVC_ABSENT && info.major_min == 0 && info.major_max == 0);
    /* Service IDs are 16-bit (D8): a wider value never aliases a service. */
    rep4_core_service_info(&core, 0x10000U | REP_SVC_TIME, &info);
    assert(info.state == REP_SVC_ABSENT && info.major_max == 0);
    const void *aliased = &core;
    assert(get(0x10000U | REP_SVC_TIME, 1, 0, &aliased) == REP_ERR_UNSUPPORTED && aliased == NULL);
    rep_limits_t limits;
    rep4_core_limits(&core, &limits);
    assert(limits.struct_size == sizeof(limits) && limits.timer_quota == TEST_TIMER_QUOTA);
    assert(limits.timer_min_period_us == TEST_MIN_PERIOD_US && limits.max_handles == REP4_HANDLE_SLOTS);
    assert(limits.event_queue_capacity == 0 && limits.alloc_alignment == 8);
    assert(limits.callback_budget_us == 70000 && limits.heap_quota_bytes == 2048);
    assert(limits.max_operations == REP4_EVENT_RECORDS && limits.reserved[0] == 0);
    /* Out-of-range configuration is clamped to what the core can hold. */
    uint32_t seeds[REP4_HANDLE_SLOTS] = {0};
    rep_limits_t wild = {.timer_quota = 1000, .timer_min_period_us = 0, .frame_quota_bytes = 518400,
                         .reserved = {7, 7}};
    rep4_core_init(&core, services, 1, seeds, &wild);
    rep4_core_limits(&core, &limits);
    assert(limits.timer_quota == REP4_TIMER_SLOTS && limits.timer_min_period_us == 1);
    assert(limits.frame_quota_bytes == 518400);
    assert(limits.reserved[0] == 0 && limits.reserved[1] == 0);
}

static uint32_t expirations_of(const rep_event_v4_t *event)
{
    rep_core_timer_event_t payload;
    assert(event->payload_length == sizeof(payload));
    memcpy(&payload, event->data, sizeof(payload));
    assert(payload.reserved == 0);
    return payload.expirations;
}

static void test_timers(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t handle = 0;
    rep_event_v4_t event;
    assert(rep4_core_timer_start(&core, 0, TEST_MIN_PERIOD_US - 1U, 0, &handle) == REP_ERR_INVALID);
    assert(rep4_core_timer_start(&core, 0, 100000, 0x2, &handle) == REP_ERR_INVALID && handle == 0);
    assert(rep4_core_timer_start(&core, 0, 100000, 0, &handle) == REP_OK && handle != 0);
    rep4_core_tick(&core, 99999);
    assert(!rep4_core_next(&core, &event));
    rep4_core_tick(&core, 100000);
    assert(rep4_core_next(&core, &event));
    assert(event.service == REP_SVC_CORE && event.kind == REP_CORE_EVENT_TIMER && event.handle == handle);
    assert(expirations_of(&event) == 1 && event.flags == 0 && event.monotonic_us == 100000);
    /* A late executor: periods that passed are counted, not replayed. */
    rep4_core_tick(&core, 450000);
    assert(rep4_core_next(&core, &event) && expirations_of(&event) == 3 && event.flags == 0);
    assert(!rep4_core_next(&core, &event));
    /* Undelivered ticks coalesce and add up. */
    rep4_core_tick(&core, 500000);
    rep4_core_tick(&core, 600000);
    assert(rep4_core_next(&core, &event) && expirations_of(&event) == 2);
    assert(event.flags == REP_EVENT_F_COALESCED);
    /* Closing discards an undelivered tick; close is idempotent. */
    rep4_core_tick(&core, 700000);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(!rep4_core_next(&core, &event));
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    rep_handle_status_t status;
    assert(rep4_core_handle_status(&core, handle, &status) == REP_OK && status.state == REP_HANDLE_CLOSED);
    assert(rep4_core_handle_close(&core, handle ^ 1U) == REP_ERR_STALE);
    /* One-shot: fires once, stays open and idle until closed. */
    assert(rep4_core_timer_start(&core, 1000000, 50000, REP_TIMER_F_ONE_SHOT, &handle) == REP_OK);
    rep4_core_tick(&core, 2000000);
    assert(rep4_core_next(&core, &event) && expirations_of(&event) == 1);
    rep4_core_tick(&core, 9000000);
    assert(!rep4_core_next(&core, &event));
    assert(rep4_core_handle_status(&core, handle, &status) == REP_OK && status.state == REP_HANDLE_OPEN);
    /* Quota: the fired one-shot still counts until closed. */
    rep_handle_t more[TEST_TIMER_QUOTA];
    for (uint32_t i = 0; i + 1U < TEST_TIMER_QUOTA; i++) {
        assert(rep4_core_timer_start(&core, 0, 50000, 0, &more[i]) == REP_OK);
    }
    rep_handle_t extra = 7;
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &extra) == REP_ERR_LIMIT && extra == 0);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &extra) == REP_OK);
}

/* timer_set re-arms or disarms a timer without a new handle. */
static void test_timer_set(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t handle = 0;
    rep_event_v4_t event;
    assert(rep4_core_timer_start(&core, 0, 50000, REP_TIMER_F_ONE_SHOT, &handle) == REP_OK);
    rep4_core_tick(&core, 50000);
    assert(rep4_core_next(&core, &event) && event.handle == handle && expirations_of(&event) == 1);
    /* Re-arm the fired one-shot: same handle, new deadline from now. */
    assert(rep4_core_timer_set(&core, 60000, handle, 30000, REP_TIMER_F_ONE_SHOT) == REP_OK);
    rep4_core_tick(&core, 89999);
    assert(!rep4_core_next(&core, &event));
    rep4_core_tick(&core, 90000);
    assert(rep4_core_next(&core, &event) && event.handle == handle && expirations_of(&event) == 1);
    rep4_core_tick(&core, 500000);
    assert(!rep4_core_next(&core, &event));
    /* Switch to periodic. */
    assert(rep4_core_timer_set(&core, 500000, handle, 100000, 0) == REP_OK);
    rep4_core_tick(&core, 700000);
    assert(rep4_core_next(&core, &event) && expirations_of(&event) == 2);
    /* Re-arming drops an undelivered tick of the previous arming. */
    rep4_core_tick(&core, 800000);
    assert(rep4_core_timer_set(&core, 800000, handle, 100000, 0) == REP_OK);
    assert(!rep4_core_next(&core, &event));
    rep4_core_tick(&core, 900000);
    assert(rep4_core_next(&core, &event) && expirations_of(&event) == 1 && event.flags == 0);
    /* Period 0 disarms; the handle stays open and counts against the quota. */
    assert(rep4_core_timer_set(&core, 900000, handle, 0, 0) == REP_OK);
    rep4_core_tick(&core, 9000000);
    assert(!rep4_core_next(&core, &event));
    rep_handle_status_t status;
    assert(rep4_core_handle_status(&core, handle, &status) == REP_OK && status.state == REP_HANDLE_OPEN);
    /* Rejections leave the timer as it was. */
    assert(rep4_core_timer_set(&core, 0, handle, TEST_MIN_PERIOD_US - 1U, 0) == REP_ERR_INVALID);
    assert(rep4_core_timer_set(&core, 0, handle, 50000, 0x2) == REP_ERR_INVALID);
    assert(rep4_core_timer_set(&core, 0, handle ^ 1U, 50000, 0) == REP_ERR_STALE);
    assert(rep4_core_timer_set(&core, 0, 0, 50000, 0) == REP_ERR_STALE);
    rep4_core_tick(&core, 10000000);
    assert(!rep4_core_next(&core, &event));
    /* A handle of another type is not a timer. */
    assert(rep4_core_timer_set(&core, 0, handle & ~(0xFU << 28), 50000, 0) == REP_ERR_STALE);
    /* A closed timer cannot be re-armed. */
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_timer_set(&core, 0, handle, 50000, 0) == REP_ERR_STALE);
    /* Stopping refuses re-arming before validating the handle. */
    rep_handle_t live = 0;
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &live) == REP_OK);
    (void)rep4_core_stop(&core);
    assert(rep4_core_timer_set(&core, 0, live, 50000, 0) == REP_ERR_STOPPING);
    rep4_core_end(&core);
    assert(rep4_core_timer_set(&core, 0, live, 50000, 0) == REP_ERR_STOPPING);
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        assert(core.events.records[i].state == REP4_RECORD_FREE);
    }
}


static uint32_t free_records(void)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        if (core.events.records[i].state == REP4_RECORD_FREE) {
            count++;
        }
    }
    return count;
}

/* Section 8.2: submit, run, complete, deliver once, read, close. */
static void test_operation_lifecycle(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t handle = 0;
    uint32_t token = 0;
    rep_event_v4_t event;
    uint32_t records = free_records();
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(handle != 0 && token != 0 && free_records() == records - 1U);
    assert(rep4_core_op_state(&core, token) == REP4_OP_PENDING && rep4_core_op_count(&core) == 1);
    uint32_t found = 0;
    rep4_op_state_t state = REP4_OP_FREE;
    assert(rep4_core_op_find(&core, REP_SVC_STORAGE, handle, &found, &state) == REP_OK);
    assert(found == token && state == REP4_OP_PENDING);
    assert(rep4_core_op_find(&core, REP_SVC_HTTP, handle, &found, &state) == REP_ERR_STALE);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_OK && !detached);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_ERR_STALE);
    assert(!rep4_core_op_should_stop(&core, token));
    uint8_t payload[REP_EVENT_DATA_SIZE + 1] = {7, 8, 9};
    assert(rep4_core_op_finish(&core, token, REP_OK, 41, payload, sizeof(payload), 500) == REP_ERR_INVALID);
    assert(rep4_core_op_state(&core, token) == REP4_OP_RUNNING);
    assert(rep4_core_op_finish(&core, token, REP_OK, 41, payload, 3, 500) == REP_OK);
    /* The first terminal transition wins. */
    assert(rep4_core_op_finish(&core, token, REP_ERR_IO, 42, NULL, 0, 600) == REP_ERR_STALE);
    assert(rep4_core_op_state(&core, token) == REP4_OP_READY);
    assert(rep4_core_next(&core, &event));
    assert(event.service == REP_SVC_STORAGE && event.kind == REP_EVENT_COMPLETED && event.handle == handle);
    assert(event.flags == (REP_EVENT_F_GUARANTEED | REP_EVENT_F_TERMINAL));
    assert(event.status == REP_OK && event.revision == 41 && event.payload_length == 3);
    assert(event.data[0] == 7 && event.data[2] == 9 && event.monotonic_us == 500);
    assert(!rep4_core_next(&core, &event));
    /* Delivered: the record is free again; the results stay until close. */
    assert(rep4_core_op_state(&core, token) == REP4_OP_RETIRED && free_records() == records);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_OK);
    assert(rep4_core_op_state(&core, token) == REP4_OP_RETIRED);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_op_state(&core, token) == REP4_OP_FREE && rep4_core_op_count(&core) == 0);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_op_find(&core, REP_SVC_STORAGE, handle, &found, &state) == REP_ERR_STALE);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_ERR_STALE);
    assert(rep4_core_op_finish(&core, token, REP_OK, 0, NULL, 0, 0) == REP_ERR_STALE);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_ERR_STALE && rep4_core_op_should_stop(&core, token));
    /* Tokens are never reused. */
    uint32_t second = 0;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &second) == REP_OK && second != token);
    /* Foreign handles: another type, another instance. */
    rep_handle_t timer = 0;
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &timer) == REP_OK);
    assert(rep4_core_op_cancel(&core, REP_SVC_CORE, timer) == REP_ERR_STALE);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, 0) == REP_ERR_STALE);
}

/* Cancellation is a request; the completion still comes exactly once. */
static void test_operation_cancel(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t handle = 0;
    uint32_t token = 0;
    rep_event_v4_t event;
    /* Cancelled before the worker took it. */
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_OK);
    assert(rep4_core_op_state(&core, token) == REP4_OP_CANCEL_REQUESTED);
    assert(rep4_core_op_should_stop(&core, token));
    assert(rep4_core_op_begin(&core, token, &detached) == REP_ERR_CANCELLED);
    assert(rep4_core_op_finish(&core, token, REP_ERR_CANCELLED, 0, NULL, 0, 10) == REP_OK);
    assert(rep4_core_next(&core, &event) && event.status == REP_ERR_CANCELLED);
    assert(!rep4_core_next(&core, &event));
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    /* Cancel racing a completion: the worker's result stands. */
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_OK);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_OK);
    assert(rep4_core_op_state(&core, token) == REP4_OP_CANCEL_REQUESTED);
    assert(rep4_core_op_should_stop(&core, token));
    assert(rep4_core_op_finish(&core, token, REP_OK, 0, NULL, 0, 20) == REP_OK);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_OK); /* after READY */
    assert(rep4_core_next(&core, &event) && event.status == REP_OK && event.handle == handle);
    assert(!rep4_core_next(&core, &event));
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    /* Closing a READY operation discards the undelivered completion. */
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(rep4_core_op_finish(&core, token, REP_OK, 0, NULL, 0, 30) == REP_OK);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(!rep4_core_next(&core, &event) && rep4_core_op_count(&core) == 0);
}

/* Closing an unfinished operation detaches it: no delivery, the worker frees. */
static void test_operation_detach(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    uint32_t records = free_records();
    rep_handle_t handle = 0;
    uint32_t token = 0;
    rep_event_v4_t event;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_OK);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_op_state(&core, token) == REP4_OP_DETACHED && free_records() == records);
    /* Detached is not cancelled: a running worker goes on (section 8.3). */
    assert(!rep4_core_op_should_stop(&core, token));
    assert(rep4_core_op_begin(&core, token, &detached) == REP_ERR_STALE); /* already begun */
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_ERR_STALE);
    assert(rep4_core_op_finish(&core, token, REP_OK, 0, NULL, 0, 10) == REP_ERR_STOPPING);
    assert(rep4_core_op_state(&core, token) == REP4_OP_FREE && !rep4_core_next(&core, &event));
    /* A detached PENDING operation is still begun, once, marked detached. */
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_OK && detached);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_ERR_STALE && !detached);
    assert(!rep4_core_op_should_stop(&core, token));
    assert(rep4_core_op_finish(&core, token, REP_OK, 0, NULL, 0, 10) == REP_ERR_STOPPING);
    assert(rep4_core_op_count(&core) == 0);
    /* Cancelled, then detached: stays cancelled, pending or running. */
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_OK);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_op_should_stop(&core, token));
    assert(rep4_core_op_begin(&core, token, &detached) == REP_ERR_CANCELLED && !detached);
    assert(rep4_core_op_finish(&core, token, REP_ERR_CANCELLED, 0, NULL, 0, 10) == REP_ERR_STOPPING);
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_OK);
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, handle) == REP_OK);
    assert(rep4_core_handle_close(&core, handle) == REP_OK);
    assert(rep4_core_op_should_stop(&core, token));
    assert(rep4_core_op_finish(&core, token, REP_ERR_CANCELLED, 0, NULL, 0, 10) == REP_ERR_STOPPING);
    assert(rep4_core_op_count(&core) == 0);
    /* Submitted during teardown: only while STOPPING, no handle, no record. */
    uint32_t late = 0;
    assert(rep4_core_op_submit_detached(&core, REP_SVC_STORAGE, &late) == REP_ERR_STOPPING && late == 0);
    rep4_core_stop(&core);
    records = free_records();
    assert(rep4_core_op_submit_detached(&core, REP_SVC_STORAGE, &late) == REP_OK && late != 0);
    assert(rep4_core_op_state(&core, late) == REP4_OP_DETACHED && free_records() == records);
    rep4_core_end(&core);
    assert(rep4_core_op_submit_detached(&core, REP_SVC_STORAGE, &token) == REP_ERR_STOPPING); /* IDLE */
    assert(rep4_core_op_state(&core, late) == REP4_OP_DETACHED); /* outlives the instance */
    assert(rep4_core_op_begin(&core, late, &detached) == REP_OK && detached);
    assert(rep4_core_op_finish(&core, late, REP_OK, 0, NULL, 0, 10) == REP_ERR_STOPPING);
    assert(!rep4_core_next(&core, &event) && rep4_core_op_count(&core) == 0);
}

/* Section 8.4: completion vs STOP in both orders; a detached operation
 * finishing after the instance ended reaches nobody. */
static void test_operation_stop(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t done = 0;
    rep_handle_t running = 0;
    rep_handle_t pending = 0;
    rep_handle_t delivered = 0;
    uint32_t done_token = 0;
    uint32_t running_token = 0;
    uint32_t pending_token = 0;
    uint32_t delivered_token = 0;
    rep_event_v4_t event;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &delivered, &delivered_token) == REP_OK);
    assert(rep4_core_op_finish(&core, delivered_token, REP_OK, 0, NULL, 0, 1) == REP_OK);
    assert(rep4_core_next(&core, &event) && event.handle == delivered);
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &done, &done_token) == REP_OK);
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &running, &running_token) == REP_OK);
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &pending, &pending_token) == REP_OK);
    assert(rep4_core_op_begin(&core, running_token, &detached) == REP_OK);
    assert(rep4_core_op_finish(&core, done_token, REP_OK, 0, NULL, 0, 2) == REP_OK); /* before STOP */
    assert(rep4_core_stop(&core) == 4);
    /* READY and RETIRED are freed undelivered; the others are DETACHED. */
    assert(rep4_core_op_state(&core, done_token) == REP4_OP_FREE);
    assert(rep4_core_op_state(&core, delivered_token) == REP4_OP_FREE);
    assert(rep4_core_op_state(&core, running_token) == REP4_OP_DETACHED);
    assert(rep4_core_op_state(&core, pending_token) == REP4_OP_DETACHED);
    assert(!rep4_core_next(&core, &event));
    rep_handle_t refused = 9;
    uint32_t refused_token = 9;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &refused, &refused_token) == REP_ERR_STOPPING);
    assert(refused == 0 && refused_token == 0);
    rep_handle_status_t status;
    assert(rep4_core_handle_status(&core, running, &status) == REP_OK && status.state == REP_HANDLE_CLOSED);
    assert(status.final_status == REP_ERR_STOPPING);
    rep4_core_end(&core);
    /* Detached operations outlive the instance and bind the next one's quota. */
    assert(rep4_core_op_count(&core) == 2);
    rep4_core_begin(&core, 2, &manifest);
    rep_handle_t fresh = 0;
    uint32_t fresh_token = 0;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &fresh, &fresh_token) == REP_OK);
    assert(rep4_core_op_begin(&core, pending_token, &detached) == REP_OK && detached);
    assert(rep4_core_op_finish(&core, running_token, REP_OK, 0, NULL, 0, 3) == REP_ERR_STOPPING);
    assert(rep4_core_op_finish(&core, pending_token, REP_OK, 0, NULL, 0, 3) == REP_ERR_STOPPING);
    assert(!rep4_core_next(&core, &event)); /* nothing reaches the new instance */
    assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, running) == REP_ERR_STALE);
    assert(rep4_core_op_count(&core) == 1);
    assert(rep4_core_op_finish(&core, fresh_token, REP_OK, 0, NULL, 0, 4) == REP_OK);
    assert(rep4_core_next(&core, &event) && event.handle == fresh);
}

/* Completions are held while suspended and delivered with F_GAP. */
static void test_operation_suspend(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t handle = 0;
    uint32_t token = 0;
    rep_event_v4_t event;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handle, &token) == REP_OK);
    rep4_core_suspend(&core);
    rep_handle_t during = 0;
    uint32_t during_token = 0;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &during, &during_token) == REP_OK);
    assert(rep4_core_op_begin(&core, token, &detached) == REP_OK);
    assert(rep4_core_op_finish(&core, token, REP_OK, 0, NULL, 0, 5) == REP_OK);
    assert(!rep4_core_next(&core, &event));
    rep4_core_resume(&core, 100);
    assert(rep4_core_next(&core, &event) && event.handle == handle);
    assert((event.flags & REP_EVENT_F_GAP) != 0 && (event.flags & REP_EVENT_F_GUARANTEED) != 0);
    assert(rep4_core_op_finish(&core, during_token, REP_OK, 0, NULL, 0, 200) == REP_OK);
    assert(rep4_core_next(&core, &event) && event.handle == during && (event.flags & REP_EVENT_F_GAP) == 0);
}

/* Admission: operations and timers share the records; a refused submit
 * leaves nothing reserved. */
static void test_operation_limits(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    /* One spare entry: the refused submit still clears its outputs. */
    rep_handle_t handles[REP4_OP_SLOTS + 1U];
    uint32_t tokens[REP4_OP_SLOTS + 1U];
    uint32_t submitted = 0;
    while (rep4_core_op_submit(&core, REP_SVC_STORAGE, &handles[submitted], &tokens[submitted]) == REP_OK) {
        submitted++;
        assert(submitted <= REP4_OP_SLOTS);
    }
    /* The handle table (32 slots) or the records (32) run out first. */
    assert(submitted == REP4_HANDLE_SLOTS && submitted == REP4_EVENT_RECORDS);
    rep_handle_t timer = 7;
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &timer) == REP_ERR_LIMIT && timer == 0);
    assert(rep4_core_handle_close(&core, handles[0]) == REP_OK); /* detaches it */
    /* A detached operation still holds its slot until the worker finishes. */
    rep_handle_t refused = 0;
    uint32_t refused_token = 0;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &refused, &refused_token) == REP_ERR_LIMIT);
    assert(rep4_core_op_finish(&core, tokens[0], REP_OK, 0, NULL, 0, 1) == REP_ERR_STOPPING);
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &handles[0], &tokens[0]) == REP_OK);
    assert(rep4_core_stop(&core) == REP4_OP_SLOTS);
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        assert(rep4_core_op_finish(&core, tokens[i], REP_OK, 0, NULL, 0, 1) == REP_ERR_STOPPING);
    }
    rep4_core_end(&core);
    assert(rep4_core_op_count(&core) == 0 && free_records() == REP4_EVENT_RECORDS);
}


/* Section 9.4: how long the executor may sleep before the next timer. */
static void test_until_due(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    assert(rep4_core_until_due(&core, 0) == UINT32_MAX); /* IDLE */
    rep4_core_begin(&core, 1, &manifest);
    assert(rep4_core_until_due(&core, 0) == UINT32_MAX); /* nothing armed */
    rep_handle_t slow = 0;
    rep_handle_t fast = 0;
    assert(rep4_core_timer_start(&core, 1000, 90000, 0, &slow) == REP_OK);
    assert(rep4_core_timer_start(&core, 1000, 30000, REP_TIMER_F_ONE_SHOT, &fast) == REP_OK);
    assert(rep4_core_until_due(&core, 1000) == 30000);
    assert(rep4_core_until_due(&core, 30999) == 1);
    assert(rep4_core_until_due(&core, 31000) == 0);
    assert(rep4_core_until_due(&core, 40000) == 0);
    rep4_core_tick(&core, 31000); /* the one-shot fired and stops counting */
    assert(rep4_core_until_due(&core, 31000) == 60000);
    assert(rep4_core_timer_set(&core, 31000, slow, 0, 0) == REP_OK); /* disarmed */
    assert(rep4_core_until_due(&core, 31000) == UINT32_MAX);
    assert(rep4_core_timer_set(&core, 31000, slow, 50000, 0) == REP_OK);
    rep4_core_suspend(&core);
    assert(rep4_core_until_due(&core, 31000) == UINT32_MAX); /* not ACTIVE */
    rep4_core_resume(&core, 31000);
    assert(rep4_core_until_due(&core, 31000) <= 50000);
    rep4_core_stop(&core);
    assert(rep4_core_until_due(&core, 31000) == UINT32_MAX);
}

/* Ticks of several timers are delivered in production order. */
static void test_timer_order(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t slow = 0;
    rep_handle_t fast = 0;
    assert(rep4_core_timer_start(&core, 0, 200000, 0, &slow) == REP_OK);
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &fast) == REP_OK);
    rep4_core_tick(&core, 50000);
    rep4_core_tick(&core, 200000);
    rep_event_v4_t event;
    assert(rep4_core_next(&core, &event) && event.handle == slow);
    assert(rep4_core_next(&core, &event) && event.handle == fast && expirations_of(&event) == 4);
    assert(event.flags == REP_EVENT_F_COALESCED);
}

static void test_suspend_resume(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t periodic = 0;
    rep_handle_t one_shot = 0;
    rep_handle_t later = 0;
    assert(rep4_core_timer_start(&core, 0, 100000, 0, &periodic) == REP_OK);
    assert(rep4_core_timer_start(&core, 0, 300000, REP_TIMER_F_ONE_SHOT, &one_shot) == REP_OK);
    assert(rep4_core_timer_start(&core, 0, 5000000, REP_TIMER_F_ONE_SHOT, &later) == REP_OK);
    rep4_core_tick(&core, 100000);
    rep4_core_suspend(&core);
    rep_event_v4_t event;
    assert(!rep4_core_next(&core, &event));
    rep4_core_tick(&core, 1000000);
    assert(!rep4_core_next(&core, &event));
    /* Resources can be acquired while suspended (section 8.3). */
    rep_handle_t during = 0;
    assert(rep4_core_timer_start(&core, 1000000, 100000, 0, &during) == REP_OK);
    rep4_core_resume(&core, 2000000);
    /* The tick held across the pause, then the one-shot that came due. */
    assert(rep4_core_next(&core, &event) && event.handle == periodic);
    assert(event.flags == REP_EVENT_F_GAP && expirations_of(&event) == 1);
    assert(rep4_core_next(&core, &event) && event.handle == one_shot && event.flags == REP_EVENT_F_GAP);
    assert(!rep4_core_next(&core, &event));
    /* Periodic phase restarts at resume: no burst of missed ticks. */
    rep4_core_tick(&core, 2099999);
    assert(!rep4_core_next(&core, &event));
    rep4_core_tick(&core, 2100000);
    assert(rep4_core_next(&core, &event) && event.handle == periodic && expirations_of(&event) == 1);
    assert(rep4_core_next(&core, &event) && event.handle == during && expirations_of(&event) == 1);
    assert(!rep4_core_next(&core, &event));
    /* The one-shot not yet due keeps its deadline. */
    assert(rep4_core_handle_close(&core, periodic) == REP_OK);
    assert(rep4_core_handle_close(&core, during) == REP_OK);
    rep4_core_tick(&core, 5000000);
    assert(rep4_core_next(&core, &event) && event.handle == later && event.flags == 0);
}

static void test_stop_and_restart(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t handles[TEST_TIMER_QUOTA];
    for (uint32_t i = 0; i < TEST_TIMER_QUOTA; i++) {
        assert(rep4_core_timer_start(&core, 0, 50000, 0, &handles[i]) == REP_OK);
    }
    rep4_core_tick(&core, 60000);
    assert(rep4_core_stop(&core) == TEST_TIMER_QUOTA);
    assert(rep4_handles_count(&core.handles, 1) == 0);
    /* After LP1: no new resources, no events; releases still succeed. */
    rep_handle_t refused = 5;
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &refused) == REP_ERR_STOPPING && refused == 0);
    rep_event_v4_t event;
    rep4_core_tick(&core, 1000000);
    assert(!rep4_core_next(&core, &event));
    for (uint32_t i = 0; i < TEST_TIMER_QUOTA; i++) {
        rep_handle_status_t status;
        assert(rep4_core_handle_close(&core, handles[i]) == REP_OK);
        assert(rep4_core_handle_status(&core, handles[i], &status) == REP_OK);
        assert(status.state == REP_HANDLE_CLOSED && status.final_status == REP_ERR_STOPPING);
    }
    /* Reads stay valid while stopping. */
    const void *table = NULL;
    assert(get(REP_SVC_CORE, 1, 0, &table) == REP_OK);
    rep4_core_end(&core);
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &refused) == REP_ERR_STOPPING);
    /* The next instance can neither use nor close the old handles. */
    rep4_core_begin(&core, 2, &manifest);
    rep_handle_t fresh = 0;
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &fresh) == REP_OK);
    for (uint32_t i = 0; i < TEST_TIMER_QUOTA; i++) {
        rep_handle_status_t status;
        assert(fresh != handles[i]);
        assert(rep4_core_handle_close(&core, handles[i]) == REP_ERR_STALE);
        assert(rep4_core_handle_status(&core, handles[i], &status) == REP_ERR_STALE);
    }
    assert(rep4_core_stop(&core) == 1);
    rep4_core_end(&core);
    assert(rep4_core_stop(&core) == 0);
}

/* Starting and closing timers many times leaks no record, slot or handle. */
static void test_churn(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    for (uint32_t instance = 1; instance <= 50; instance++) {
        rep4_core_begin(&core, instance, &manifest);
        for (uint32_t round = 0; round < 200; round++) {
            rep_handle_t handle = 0;
            assert(rep4_core_timer_start(&core, 0, 50000, round % 2U, &handle) == REP_OK);
            rep4_core_tick(&core, 50000);
            if (round % 3U == 0) {
                rep_event_v4_t event;
                assert(rep4_core_next(&core, &event) && event.handle == handle);
            }
            assert(rep4_core_handle_close(&core, handle) == REP_OK);
        }
        rep_handle_t kept = 0;
        assert(rep4_core_timer_start(&core, 0, 50000, 0, &kept) == REP_OK);
        assert(rep4_core_stop(&core) == 1);
        rep4_core_end(&core);
    }
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        assert(core.events.records[i].state == REP4_RECORD_FREE);
    }
}

static rep_event_v4_t state_event(uint16_t kind, uint32_t value)
{
    rep_event_v4_t event;
    memset(&event, 0, sizeof(event));
    event.kind = kind;
    event.payload_length = sizeof(value);
    memcpy(event.data, &value, sizeof(value));
    return event;
}

static uint32_t event_value(const rep_event_v4_t *event)
{
    uint32_t value = 0;
    memcpy(&value, event->data, sizeof(value));
    return value;
}

/* Section 8.2 subscriptions: latest value per handle, topic filter, close,
 * suspend, stop, limits, and no use across instances. */
static void test_subscriptions(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep_handle_t refused = 7;
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &refused) == REP_ERR_STOPPING && refused == 0);
    rep4_core_begin(&core, 1, &manifest);
    rep_event_v4_t event = state_event(0x100, 1);
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 0); /* nobody subscribed */
    rep_handle_t a = 0;
    rep_handle_t b = 0;
    rep_handle_t other = 0;
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &a) == REP_OK && a != 0);
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &b) == REP_OK && b != 0 && b != a);
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 2, &other) == REP_OK);
    assert(rep4_core_sub_count(&core, REP_SVC_POWER, 1) == 2);
    assert(rep4_core_sub_count(&core, REP_SVC_POWER, 2) == 1);
    assert(rep4_core_sub_count(&core, REP_SVC_MOTION, 1) == 0);
    rep_handle_status_t status;
    assert(rep4_core_handle_status(&core, a, &status) == REP_OK);
    assert(status.service == REP_SVC_POWER && status.state == REP_HANDLE_OPEN);

    /* Two updates before delivery: one event per handle, the latest, coalesced. */
    event = state_event(0x100, 1);
    event.service = REP_SVC_CORE; /* the core sets the service and handle */
    event.handle = 99;
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 2);
    event = state_event(0x100, 2);
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 2);
    rep_event_v4_t got;
    bool seen_a = false;
    bool seen_b = false;
    for (int i = 0; i < 2; i++) {
        assert(rep4_core_next(&core, &got));
        assert(got.service == REP_SVC_POWER && got.kind == 0x100 && event_value(&got) == 2);
        assert((got.flags & REP_EVENT_F_COALESCED) != 0);
        seen_a = seen_a || got.handle == a;
        seen_b = seen_b || got.handle == b;
    }
    assert(seen_a && seen_b && !rep4_core_next(&core, &got));

    /* post_handle reaches only that subscription; a timer or stale handle is refused. */
    rep_handle_t timer = 0;
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &timer) == REP_OK);
    event = state_event(0x100, 3);
    assert(rep4_core_sub_post_handle(&core, b, &event) == REP_OK);
    assert(rep4_core_sub_post_handle(&core, timer, &event) == REP_ERR_STALE);
    assert(rep4_core_sub_post_handle(&core, 0, &event) == REP_ERR_STALE);
    assert(rep4_core_next(&core, &got) && got.handle == b && event_value(&got) == 3);
    assert(!rep4_core_next(&core, &got));

    /* Close: an undelivered update goes with the handle; its record is free. */
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 2);
    assert(rep4_core_handle_close(&core, a) == REP_OK);
    assert(rep4_core_sub_count(&core, REP_SVC_POWER, 1) == 1);
    assert(rep4_core_next(&core, &got) && got.handle == b);
    assert(!rep4_core_next(&core, &got));
    assert(rep4_core_sub_post_handle(&core, a, &event) == REP_ERR_STALE);
    assert(rep4_core_handle_close(&core, a) == REP_OK); /* idempotent */

    /* Suspend: the latest update waits and arrives with F_GAP. */
    rep4_core_suspend(&core);
    event = state_event(0x100, 4);
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 1);
    event = state_event(0x100, 5);
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 1);
    assert(!rep4_core_next(&core, &got));
    rep4_core_resume(&core, 0);
    assert(rep4_core_next(&core, &got) && got.handle == b && event_value(&got) == 5);
    assert((got.flags & REP_EVENT_F_GAP) != 0);
    assert(!rep4_core_next(&core, &got));

    /* Limits: slots first; the records are shared with operations and timers. */
    assert(rep4_core_handle_close(&core, timer) == REP_OK);
    assert(rep4_core_handle_close(&core, other) == REP_OK);
    rep_handle_t subs[REP4_SUB_SLOTS];
    subs[0] = b;
    for (uint32_t i = 1; i < REP4_SUB_SLOTS; i++) {
        assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &subs[i]) == REP_OK);
    }
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &refused) == REP_ERR_LIMIT && refused == 0);
    for (uint32_t i = 1; i < REP4_SUB_SLOTS; i++) {
        assert(rep4_core_handle_close(&core, subs[i]) == REP_OK);
    }
    rep_handle_t ops[REP4_OP_SLOTS];
    uint32_t tokens[REP4_OP_SLOTS];
    uint32_t taken = 0;
    while (taken < REP4_OP_SLOTS && rep4_core_op_submit(&core, REP_SVC_STORAGE, &ops[taken], &tokens[taken]) == REP_OK) {
        taken++;
    }
    assert(taken == REP4_EVENT_RECORDS - 1); /* one record is b's */
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &refused) == REP_ERR_LIMIT && refused == 0);
    for (uint32_t i = 0; i < taken; i++) {
        assert(rep4_core_op_cancel(&core, REP_SVC_STORAGE, ops[i]) == REP_OK);
        assert(rep4_core_handle_close(&core, ops[i]) == REP_OK);
    }
    rep4_released_t released[REP4_OP_SLOTS];
    (void)rep4_core_take_released(&core, released, REP4_OP_SLOTS);

    /* Stop: closed with STOPPING, nothing posted, nothing opened. */
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 1);
    assert(rep4_core_stop(&core) >= 1);
    assert(rep4_core_sub_count(&core, REP_SVC_POWER, 1) == 0);
    assert(rep4_core_sub_post(&core, REP_SVC_POWER, 1, &event) == 0);
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &refused) == REP_ERR_STOPPING);
    assert(!rep4_core_next(&core, &got));
    assert(rep4_core_handle_status(&core, b, &status) == REP_OK);
    assert(status.state == REP_HANDLE_CLOSED && status.final_status == REP_ERR_STOPPING);
    rep4_core_end(&core);

    /* The next instance starts with none and cannot reach the old handle. */
    rep4_core_begin(&core, 2, &manifest);
    assert(rep4_core_sub_count(&core, REP_SVC_POWER, 1) == 0);
    assert(rep4_core_sub_post_handle(&core, b, &event) == REP_ERR_STALE);
    rep_handle_t fresh = 0;
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &fresh) == REP_OK && fresh != b);
    assert(rep4_core_handle_close(&core, b) == REP_ERR_STALE);
    rep4_core_end(&core);
}

/* Admission refusals are expected and counted apart from leaks; a record or
 * operation left behind by a stop is a leak (injected here). */
static void test_refusals_and_leaks(void)
{
    boot();
    roundie_elf_manifest_t manifest = default_manifest();
    rep4_core_begin(&core, 1, &manifest);
    rep_handle_t timers[TEST_TIMER_QUOTA];
    for (uint32_t i = 0; i < TEST_TIMER_QUOTA; i++) {
        assert(rep4_core_timer_start(&core, 0, 50000, 0, &timers[i]) == REP_OK);
    }
    rep_handle_t extra = 0;
    assert(core.admission_refused == 0);
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &extra) == REP_ERR_LIMIT);
    assert(core.admission_refused == 1);
    rep_handle_t sub = 0;
    assert(rep4_core_sub_open(&core, REP_SVC_POWER, 1, &sub) == REP_OK);
    rep_handle_t op = 0;
    uint32_t token = 0;
    assert(rep4_core_op_submit(&core, REP_SVC_STORAGE, &op, &token) == REP_OK);
    /* A clean stop with a timer, a subscription and an operation open. */
    (void)rep4_core_stop(&core);
    assert(core.leaked == 0 && core.events.total_lost == 0);
    rep4_core_end(&core);
    assert(core.leaked == 0 && core.admission_refused == 1);

    /* Injected: a timer slot left open after its handle was closed, and a
     * completion too large to deliver. */
    rep4_core_begin(&core, 2, &manifest);
    assert(rep4_core_timer_start(&core, 0, 50000, 0, &timers[0]) == REP_OK);
    rep4_timer_t stale = core.timers[0];
    assert(rep4_core_handle_close(&core, timers[0]) == REP_OK);
    core.timers[0] = stale;
    uint8_t large[REP_EVENT_DATA_SIZE + 1] = {0};
    assert(rep4_core_op_finish(&core, 1, 0, 0, large, sizeof(large), 0) == REP_ERR_INVALID);
    assert(core.events.total_lost == 1);
    (void)rep4_core_stop(&core);
    assert(core.leaked == 1);
    rep4_core_end(&core);
    core.leaked = 0;

    /* Injected: a reserved record nothing owns. */
    rep4_core_begin(&core, 2, &manifest);
    uint32_t orphan = 0;
    assert(rep4_events_reserve(&core.events, REP4_RECORD_STATE, &orphan) == REP_OK);
    (void)rep4_core_stop(&core);
    assert(core.leaked == 1);
    rep4_core_end(&core);
}

int main(void)
{
    test_refusals_and_leaks();
    test_manifest_check();
    test_service_get();
    test_service_info_and_limits();
    test_timers();
    test_timer_set();
    test_timer_order();
    test_suspend_resume();
    test_stop_and_restart();
    test_churn();
    test_operation_lifecycle();
    test_operation_cancel();
    test_operation_detach();
    test_operation_stop();
    test_operation_suspend();
    test_operation_limits();
    test_until_due();
    test_subscriptions();
    puts("rep4 core: OK");
    return 0;
}
