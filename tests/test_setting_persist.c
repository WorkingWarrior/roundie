/* Host test of the pending-setting writer (F3). */
#include <assert.h>
#include <stdio.h>
#include "setting_persist.h"

static unsigned writes;
static bool write_ok;
static roundie_setting_t *changed_during_write;

static bool write_value(void)
{
    writes++;
    if (changed_during_write != NULL) {
        roundie_setting_changed(changed_during_write);
        changed_during_write = NULL;
    }
    return write_ok;
}

int main(void)
{
    static roundie_setting_t setting = {.write = write_value};
    write_ok = true;
    assert(roundie_setting_persist(&setting, 0) == ROUNDIE_SETTING_STORED && writes == 0);
    roundie_setting_changed(&setting);
    assert(roundie_setting_persist(&setting, 1) == ROUNDIE_SETTING_STORED && writes == 1);

    /* A failed write stays pending, is reported once and retried later. */
    write_ok = false;
    roundie_setting_changed(&setting);
    assert(roundie_setting_persist(&setting, 100) == ROUNDIE_SETTING_FAILED && writes == 2);
    assert(roundie_setting_persist(&setting, 101) == ROUNDIE_SETTING_PENDING && writes == 2);
    assert(roundie_setting_persist(&setting, 100 + ROUNDIE_SETTING_RETRY_US) == ROUNDIE_SETTING_PENDING);
    assert(writes == 3);
    /* A new change is written at once and its failure reported again. */
    roundie_setting_changed(&setting);
    assert(roundie_setting_persist(&setting, 101 + ROUNDIE_SETTING_RETRY_US) == ROUNDIE_SETTING_FAILED);
    assert(writes == 4);
    /* A restart does not wait for the retry time. */
    write_ok = true;
    assert(roundie_setting_persist(&setting, INT64_MAX) == ROUNDIE_SETTING_STORED && writes == 5);
    assert(!setting.failed);

    /* A change made while writing is written next. */
    roundie_setting_changed(&setting);
    changed_during_write = &setting;
    assert(roundie_setting_persist(&setting, 0) == ROUNDIE_SETTING_STORED && writes == 6);
    assert(roundie_setting_persist(&setting, 0) == ROUNDIE_SETTING_STORED && writes == 7);
    assert(roundie_setting_persist(&setting, 0) == ROUNDIE_SETTING_STORED && writes == 7);
    puts("setting persist: OK");
    return 0;
}
