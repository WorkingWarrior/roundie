/* Host test of the deadline table. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/deadline4_state.h"

int main(void)
{
    static roundie_deadline_table_t table;
    static const uint8_t a[32] = {1};
    static const uint8_t b[32] = {2};
    memset(&table, 0x5a, sizeof(table)); /* memory that was not retained */
    rep4_deadline_load(&table);
    assert(rep4_deadline_delay(&table, 0, -1) == -1);

    rep_deadline_state_t state;
    assert(rep4_deadline_arm(&table, "p", a, "k1", 2, 5000000) == REP_OK);
    assert(rep4_deadline_arm(&table, "p", a, "k1", 2, 3000000) == REP_OK); /* replaced */
    rep4_deadline_read(&table, "p", "k1", 2, 1000000, -1, &state);
    assert(state.state == REP_DEADLINE_ARMED && state.remaining_ms == 2000 && rep4_deadline_delay(&table, 1000000, -1) == 2000000);
    rep4_deadline_read(&table, "q", "k1", 2, 0, -1, &state); /* another package's key */
    assert(state.state == REP_DEADLINE_NONE);
    assert(rep4_deadline_cancel(&table, "q", "k1", 2) == REP_ERR_STALE);

    /* Retained: a reload keeps it, a corrupted byte drops it. */
    roundie_deadline_table_t copy = table;
    rep4_deadline_load(&copy);
    assert(rep4_deadline_delay(&copy, 0, -1) == 3000000);
    copy.record[0].due_us++;
    rep4_deadline_load(&copy);
    assert(rep4_deadline_delay(&copy, 0, -1) == -1);

    /* Limits: four records of a package, eight in all. */
    assert(rep4_deadline_arm(&table, "p", a, "k2", 2, 9000000) == REP_OK);
    assert(rep4_deadline_arm(&table, "p", a, "k3", 2, 9000000) == REP_OK);
    assert(rep4_deadline_arm(&table, "p", a, "k4", 2, 9000000) == REP_OK);
    assert(rep4_deadline_arm(&table, "p", a, "k5", 2, 9000000) == REP_ERR_LIMIT);
    assert(rep4_deadline_arm(&table, "p", a, "k4", 2, 9000000) == REP_OK);
    for (char i = '1'; i <= '4'; i++) {
        char key[2] = {'q', i};
        assert(rep4_deadline_arm(&table, "q", b, key, 2, 8000000) == REP_OK);
    }
    assert(rep4_deadline_arm(&table, "r", a, "x", 1, 1) == REP_ERR_LIMIT);

    /* Fire, then cancel is too late; acknowledge removes it. */
    bool fired = false;
    assert(rep4_deadline_fire(&table, 2999999, -1, &fired) == NULL && !fired);
    const roundie_deadline_record_t *record = rep4_deadline_fire(&table, 3000000, -1, &fired);
    assert(record != NULL && fired && memcmp(record->key, "k1", 2) == 0);
    assert(rep4_deadline_cancel(&table, "p", "k1", 2) == REP_ERR_STALE);
    rep4_deadline_read(&table, "p", "k1", 2, 4000000, -1, &state);
    assert(state.state == REP_DEADLINE_FIRED && state.remaining_ms == 0);
    record = rep4_deadline_fire(&table, 3000001, -1, &fired);
    assert(record != NULL && !fired);
    roundie_deadline_record_t shown = *record;
    rep4_deadline_acknowledge(&table, &shown);
    assert(rep4_deadline_fire(&table, 3000002, -1, &fired) == NULL);
    /* A key armed again after it was shown survives the acknowledge. */
    assert(rep4_deadline_arm(&table, "p", a, "k1", 2, 7000000) == REP_OK);
    rep4_deadline_acknowledge(&table, &shown);
    rep4_deadline_read(&table, "p", "k1", 2, 0, -1, &state);
    assert(state.state == REP_DEADLINE_ARMED);

    /* Purge: the same digest stays, another or none goes. */
    rep4_deadline_purge(&table, "p", a);
    assert(rep4_deadline_delay(&table, 0, -1) == 7000000);
    rep4_deadline_purge(&table, "p", b);
    assert(rep4_deadline_delay(&table, 0, -1) == 8000000);
    rep4_deadline_purge(&table, "q", NULL);
    assert(rep4_deadline_delay(&table, 0, -1) == -1);
    /* Wall-clock alarms: wait while the time is unknown, stored and loaded. */
    const int64_t noon = 1800000000;
    assert(rep4_deadline_arm_at(&table, "p", a, "al", 2, noon) == REP_OK);
    assert(rep4_deadline_delay(&table, 0, -1) == 60000000);
    assert(rep4_deadline_delay(&table, 0, noon - 3600) == 60000000);
    assert(rep4_deadline_delay(&table, 0, noon - 5) == 5000000);
    assert(rep4_deadline_delay(&table, 0, noon + 5) == 0);
    rep4_deadline_read(&table, "p", "al", 2, 0, noon - 60, &state);
    assert(state.flags == REP_DEADLINE_STATE_ABSOLUTE && state.remaining_ms == 60000);
    rep4_deadline_read(&table, "p", "al", 2, 0, -1, &state);
    assert(state.state == REP_DEADLINE_ARMED && state.remaining_ms == 0);
    /* The sleep limit: the real due time, not the once-a-minute poll. */
    assert(rep4_deadline_until(&table, 0, -1) == -1); /* the alarm waits for the time */
    assert(rep4_deadline_until(&table, 0, noon - 3600) == 3600000000LL);
    assert(rep4_deadline_until(&table, 0, noon + 5) == 0); /* overdue */
    assert(rep4_deadline_arm(&table, "p", a, "k1", 2, 7000000) == REP_OK);
    assert(rep4_deadline_until(&table, 0, -1) == 7000000);
    assert(rep4_deadline_until(&table, 8000000, noon - 3600) == 0);
    assert(rep4_deadline_until(&table, 0, noon - 3600) == 7000000);
    assert(rep4_deadline_cancel(&table, "p", "k1", 2) == REP_OK);
    /* A sleep clock found fast: relative deadlines move, alarms do not. */
    assert(rep4_deadline_arm(&table, "p", a, "k9", 2, 5000000) == REP_OK);
    rep4_deadline_shift(&table, 9000000);
    assert(rep4_deadline_until(&table, 0, -1) == 14000000);
    assert(rep4_deadline_until(&table, 0, noon - 3600) == 14000000);
    assert(rep4_deadline_cancel(&table, "p", "k9", 2) == REP_OK);
    assert(rep4_deadline_until(&table, 0, noon - 3600) == 3600000000LL);
    static roundie_deadline_store_t store;
    rep4_deadline_export(&table, &store);
    assert(store.count == 1 && store.version == 1);
    static roundie_deadline_table_t after_power_loss;
    rep4_deadline_load(&after_power_loss);
    assert(rep4_deadline_import(&after_power_loss, &store));
    assert(rep4_deadline_fire(&after_power_loss, 0, -1, &fired) == NULL);
    assert(rep4_deadline_fire(&after_power_loss, 0, noon - 1, &fired) == NULL);
    record = rep4_deadline_fire(&after_power_loss, 0, noon + 7200, &fired); /* late */
    assert(record != NULL && fired && record->utc_s == noon);
    /* A damaged blob or another version changes nothing. */
    roundie_deadline_store_t bad = store;
    bad.record[0].utc_s++;
    assert(!rep4_deadline_import(&after_power_loss, &bad));
    bad = store;
    bad.version = 2;
    assert(!rep4_deadline_import(&after_power_loss, &bad));
    rep4_deadline_read(&after_power_loss, "p", "al", 2, 0, noon, &state);
    assert(state.state == REP_DEADLINE_FIRED);
    puts("rep4 deadline: ok");
    return 0;
}
