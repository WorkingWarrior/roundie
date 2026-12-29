/* ABI 4 handle table (components/roundie_elf/rep4_handles.c), conformance
 * test T6 of docs/device-services.md section 16: stale after close, after
 * revoke and after instance restart; forged values; idempotent release;
 * generation retirement. Host unit test under ASan/UBSan. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../components/roundie_elf/rep4_handles.h"

static rep4_handle_table_t table;

static void init_with(uint32_t base)
{
    uint32_t seeds[REP4_HANDLE_SLOTS];
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        seeds[i] = base + i * UINT32_C(0x9E3779B9);
    }
    rep4_handles_init(&table, seeds);
}

static rep_handle_t open_timer(uint32_t owner, uint32_t resource)
{
    rep_handle_t handle = 0;
    assert(rep4_handles_open(&table, owner, REP4_HANDLE_TYPE_TIMER, REP_SVC_CORE, resource, &handle) == REP_OK);
    assert(handle != 0);
    return handle;
}

static int32_t lookup(uint32_t owner, rep_handle_t handle)
{
    uint32_t resource = 0;
    return rep4_handles_lookup(&table, owner, handle, REP4_HANDLE_TYPE_TIMER, &resource);
}

static int32_t close_handle(uint32_t owner, rep_handle_t handle, bool *was_live)
{
    uint32_t resource = 0;
    return rep4_handles_close(&table, owner, handle, REP_OK, &resource, was_live);
}

static void test_open_lookup_close(void)
{
    init_with(7);
    rep_handle_t handle = open_timer(1, 42);
    uint32_t resource = 0;
    assert(rep4_handles_lookup(&table, 1, handle, REP4_HANDLE_TYPE_TIMER, &resource) == REP_OK);
    assert(resource == 42);
    rep_handle_status_t status;
    assert(rep4_handles_status(&table, 1, handle, &status) == REP_OK);
    assert(status.struct_size == sizeof(status) && status.state == REP_HANDLE_OPEN &&
           status.service == REP_SVC_CORE && status.final_status == REP_OK && status.reserved == 0);
    assert(rep4_handles_count(&table, 1) == 1);

    bool was_live = false;
    resource = 0;
    assert(rep4_handles_close(&table, 1, handle, REP_ERR_CANCELLED, &resource, &was_live) == REP_OK);
    assert(was_live && resource == 42);
    /* Stale after close, but close and status still accept the tombstone. */
    assert(lookup(1, handle) == REP_ERR_STALE);
    assert(close_handle(1, handle, &was_live) == REP_OK && !was_live);
    assert(close_handle(1, handle, &was_live) == REP_OK && !was_live);
    assert(rep4_handles_status(&table, 1, handle, &status) == REP_OK);
    assert(status.state == REP_HANDLE_CLOSED && status.final_status == REP_ERR_CANCELLED);
    assert(rep4_handles_revoke(&table, 1, handle, false, REP_ERR_DENIED) == REP_ERR_STALE);
    assert(rep4_handles_count(&table, 1) == 0);
}

static void test_revoke_and_expire(void)
{
    init_with(99);
    for (int expired = 0; expired <= 1; expired++) {
        rep_handle_t handle = open_timer(3, 1);
        assert(rep4_handles_revoke(&table, 3, handle, expired != 0, REP_ERR_DENIED) == REP_OK);
        /* Revoked is not stale: calls get UNAVAILABLE, status gives the reason. */
        assert(lookup(3, handle) == REP_ERR_UNAVAILABLE);
        assert(rep4_handles_revoke(&table, 3, handle, false, REP_ERR_IO) == REP_ERR_STALE);
        rep_handle_status_t status;
        assert(rep4_handles_status(&table, 3, handle, &status) == REP_OK);
        assert(status.state == (expired ? REP_HANDLE_EXPIRED : REP_HANDLE_REVOKED));
        assert(status.final_status == REP_ERR_DENIED);
        assert(rep4_handles_count(&table, 3) == 1);
        rep_handle_t owned = 0;
        assert(rep4_handles_next_owned(&table, 3, &owned) && owned == handle);
        /* Another instance cannot see or close it. */
        assert(lookup(4, handle) == REP_ERR_STALE);
        bool was_live = true;
        assert(close_handle(4, handle, &was_live) == REP_ERR_STALE && !was_live);
        /* Closing keeps the system's reason in the tombstone. */
        uint32_t resource = 0;
        assert(rep4_handles_close(&table, 3, handle, REP_OK, &resource, &was_live) == REP_OK && was_live);
        assert(rep4_handles_status(&table, 3, handle, &status) == REP_OK);
        assert(status.state == REP_HANDLE_CLOSED && status.final_status == REP_ERR_DENIED);
        assert(close_handle(3, handle, &was_live) == REP_OK && !was_live);
    }
}

static void test_instance_restart(void)
{
    init_with(1234);
    rep_handle_t first[4];
    for (int i = 0; i < 4; i++) {
        first[i] = open_timer(10, (uint32_t)i);
    }
    assert(rep4_handles_revoke(&table, 10, first[2], false, REP_ERR_UNAVAILABLE) == REP_OK);
    /* Teardown closes every live handle of the instance, revoked ones too. */
    rep_handle_t handle = 0;
    uint32_t closed = 0;
    while (rep4_handles_next_owned(&table, 10, &handle)) {
        bool was_live = false;
        assert(close_handle(10, handle, &was_live) == REP_OK && was_live);
        closed++;
    }
    assert(closed == 4 && rep4_handles_count(&table, 10) == 0);
    /* The next instance fills every slot; the old values never resolve. */
    rep_handle_t second[REP4_HANDLE_SLOTS];
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        second[i] = open_timer(11, i);
    }
    for (int i = 0; i < 4; i++) {
        bool was_live = false;
        assert(lookup(11, first[i]) == REP_ERR_STALE);
        assert(lookup(10, first[i]) == REP_ERR_STALE);
        assert(close_handle(11, first[i], &was_live) == REP_ERR_STALE);
        /* The slot was reused, so the old instance's tombstone is gone. */
        assert(close_handle(10, first[i], &was_live) == REP_ERR_STALE);
        for (uint32_t j = 0; j < REP4_HANDLE_SLOTS; j++) {
            assert(first[i] != second[j]);
        }
    }
    rep_handle_t extra = 0;
    assert(rep4_handles_open(&table, 11, REP4_HANDLE_TYPE_TIMER, REP_SVC_CORE, 0, &extra) == REP_ERR_LIMIT);
    assert(extra == 0);
}

static void test_forged_and_wrong_type(void)
{
    init_with(0xABCDEF);
    rep_handle_t handle = open_timer(5, 9);
    uint32_t resource = 0;
    assert(rep4_handles_lookup(&table, 5, handle, (rep4_handle_type_t)2, &resource) == REP_ERR_STALE);
    assert(lookup(5, 0) == REP_ERR_STALE);
    assert(lookup(0, handle) == REP_ERR_STALE);
    /* Every single-bit change of a valid handle is refused. */
    for (unsigned bit = 0; bit < 32; bit++) {
        rep_handle_t forged = handle ^ (UINT32_C(1) << bit);
        bool was_live = false;
        rep_handle_status_t status;
        assert(lookup(5, forged) == REP_ERR_STALE);
        assert(rep4_handles_status(&table, 5, forged, &status) == REP_ERR_STALE);
        assert(close_handle(5, forged, &was_live) == REP_ERR_STALE);
        assert(rep4_handles_revoke(&table, 5, forged, false, REP_ERR_IO) == REP_ERR_STALE);
    }
    /* Random values: only the one live handle resolves. */
    srand(1);
    for (int i = 0; i < 2000000; i++) {
        rep_handle_t forged = ((uint32_t)rand() << 16) ^ (uint32_t)rand();
        int32_t result = lookup(5, forged);
        assert(result == (forged == handle ? REP_OK : REP_ERR_STALE));
    }
    assert(lookup(5, handle) == REP_OK);
    assert(rep4_handles_open(&table, 5, (rep4_handle_type_t)0, 0, 0, &handle) == REP_ERR_INVALID);
    assert(rep4_handles_open(&table, 5, (rep4_handle_type_t)16, 0, 0, &handle) == REP_ERR_INVALID);
    assert(rep4_handles_open(&table, 0, REP4_HANDLE_TYPE_TIMER, 0, 0, &handle) == REP_ERR_INVALID);
    assert(rep4_handles_open(&table, 5, REP4_HANDLE_TYPE_TIMER, 0, 0, NULL) == REP_ERR_INVALID);
}

/* The least recently freed slot is reused first, so a tombstone survives
 * until every other free slot has been used. */
static void test_tombstone_lifetime(void)
{
    init_with(5);
    rep_handle_t handle = open_timer(2, 0);
    bool was_live = false;
    assert(close_handle(2, handle, &was_live) == REP_OK && was_live);
    rep_handle_t others[REP4_HANDLE_SLOTS - 1];
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS - 1; i++) {
        others[i] = open_timer(2, i);
        assert(close_handle(2, handle, &was_live) == REP_OK && !was_live);
    }
    rep_handle_t reused = open_timer(2, 99);
    assert(((reused >> 20) & 0xFF) == ((handle >> 20) & 0xFF) && reused != handle);
    assert(close_handle(2, handle, &was_live) == REP_ERR_STALE);
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS - 1; i++) {
        assert(lookup(2, others[i]) == REP_OK);
    }
}

/* One free slot cycles through all 2^20 generations exactly once, then
 * retires; no handle value repeats. */
static void test_generation_retirement(void)
{
    init_with(0xFFFFE); /* near the top: the counter wraps through zero */
    rep_handle_t held[REP4_HANDLE_SLOTS - 1];
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS - 1; i++) {
        held[i] = open_timer(8, i);
    }
    uint32_t generations = UINT32_C(1) << REP4_HANDLE_GENERATION_BITS;
    unsigned char *seen = calloc(generations / 8, 1);
    assert(seen != NULL);
    for (uint32_t i = 0; i < generations; i++) {
        rep_handle_t handle = open_timer(8, i);
        uint32_t generation = handle & REP4_HANDLE_GENERATION_MASK;
        assert((seen[generation / 8] & (1U << (generation % 8))) == 0);
        seen[generation / 8] |= (unsigned char)(1U << (generation % 8));
        bool was_live = false;
        assert(close_handle(8, handle, &was_live) == REP_OK && was_live);
    }
    free(seen);
    rep_handle_t handle = 0;
    assert(rep4_handles_open(&table, 8, REP4_HANDLE_TYPE_TIMER, REP_SVC_CORE, 0, &handle) == REP_ERR_LIMIT);
    /* A retired slot stays retired; the others are unaffected. */
    bool was_live = false;
    assert(close_handle(8, held[0], &was_live) == REP_OK && was_live);
    rep_handle_t next = open_timer(8, 0);
    assert(((next >> 20) & 0xFF) == ((held[0] >> 20) & 0xFF));
    assert(rep4_handles_count(&table, 8) == REP4_HANDLE_SLOTS - 1);
}

int main(void)
{
    test_open_lookup_close();
    test_revoke_and_expire();
    test_instance_restart();
    test_forged_and_wrong_type();
    test_tombstone_lifetime();
    test_generation_retirement();
    puts("rep4 handles: OK");
    return 0;
}
