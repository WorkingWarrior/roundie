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
    assert(rep4_deadline_next(&table) == -1);

    rep_deadline_state_t state;
    assert(rep4_deadline_arm(&table, "p", a, "k1", 2, 5000000) == REP_OK);
    assert(rep4_deadline_arm(&table, "p", a, "k1", 2, 3000000) == REP_OK); /* replaced */
    rep4_deadline_read(&table, "p", "k1", 2, 1000000, &state);
    assert(state.state == REP_DEADLINE_ARMED && state.remaining_ms == 2000 && rep4_deadline_next(&table) == 3000000);
    rep4_deadline_read(&table, "q", "k1", 2, 0, &state); /* another package's key */
    assert(state.state == REP_DEADLINE_NONE);
    assert(rep4_deadline_cancel(&table, "q", "k1", 2) == REP_ERR_STALE);

    /* Retained: a reload keeps it, a corrupted byte drops it. */
    roundie_deadline_table_t copy = table;
    rep4_deadline_load(&copy);
    assert(rep4_deadline_next(&copy) == 3000000);
    copy.record[0].due_us++;
    rep4_deadline_load(&copy);
    assert(rep4_deadline_next(&copy) == -1);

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
    assert(rep4_deadline_fire(&table, 2999999, &fired) == NULL && !fired);
    const roundie_deadline_record_t *record = rep4_deadline_fire(&table, 3000000, &fired);
    assert(record != NULL && fired && memcmp(record->key, "k1", 2) == 0);
    assert(rep4_deadline_cancel(&table, "p", "k1", 2) == REP_ERR_STALE);
    rep4_deadline_read(&table, "p", "k1", 2, 4000000, &state);
    assert(state.state == REP_DEADLINE_FIRED && state.remaining_ms == 0);
    record = rep4_deadline_fire(&table, 3000001, &fired);
    assert(record != NULL && !fired);
    roundie_deadline_record_t shown = *record;
    rep4_deadline_acknowledge(&table, &shown);
    assert(rep4_deadline_fire(&table, 3000002, &fired) == NULL);
    /* A key armed again after it was shown survives the acknowledge. */
    assert(rep4_deadline_arm(&table, "p", a, "k1", 2, 7000000) == REP_OK);
    rep4_deadline_acknowledge(&table, &shown);
    rep4_deadline_read(&table, "p", "k1", 2, 0, &state);
    assert(state.state == REP_DEADLINE_ARMED);

    /* Purge: the same digest stays, another or none goes. */
    rep4_deadline_purge(&table, "p", a);
    assert(rep4_deadline_next(&table) == 7000000);
    rep4_deadline_purge(&table, "p", b);
    assert(rep4_deadline_next(&table) == 8000000);
    rep4_deadline_purge(&table, "q", NULL);
    assert(rep4_deadline_next(&table) == -1);
    puts("rep4 deadline: ok");
    return 0;
}
