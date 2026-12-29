/* ABI 4 time and deadline services v1 (docs/device-services.md section 12.11).
 *
 * The table belongs to the system: the services change it for the bound
 * package, the GUI task fires and acknowledges. Lock order: deadline_lock
 * alone. */
#include <string.h>
#include "esp_log.h"
#include "deadline4_state.h"
#include "manager_private.h"
#include "rep4_struct.h"

static roundie_lock_t deadline_lock = ROUNDIE_LOCK_INITIALIZER;
static roundie_elf_deadline_port_t port;
static roundie_deadline_table_t *table;
static char bound_package[ROUNDIE_DEADLINE_PACKAGE_MAX];
static uint8_t bound_digest[32];
/* Retained-clock time from which poll() looks at the wall clock again. */
static int64_t poll_due;

/* Seconds since 1970 UTC, or -1 while unknown. No lock held. */
static int64_t utc_now(void)
{
    uint32_t days = 0;
    uint32_t ms_of_day = 0;
    int64_t utc = 0;
    return port.wall != NULL && port.wall(&days, &ms_of_day, &utc) ? utc : -1;
}

/* A stored alarm may have changed. No lock held. */
static void stored_changed(void)
{
    if (port.changed != NULL) {
        port.changed();
    }
}

/* Tells the owner when the next record is due. No lock held. */
static void reschedule(void)
{
    int64_t now = port.clock_us();
    int64_t utc = utc_now();
    roundie_lock(&deadline_lock);
    int64_t delay = rep4_deadline_delay(table, now, utc);
    poll_due = delay < 0 ? INT64_MAX : now + delay;
    roundie_unlock(&deadline_lock);
    if (port.schedule != NULL) {
        port.schedule(delay);
    }
}

/* Caller checks and the key, copied out of the application. */
static int32_t admit(uint32_t instance, const char *key, uint32_t key_length, char copy[REP_DEADLINE_KEY_MAX])
{
    if (key_length == 0 || key_length > REP_DEADLINE_KEY_MAX ||
        !roundie_elf_app_range(instance, key, key_length, false)) {
        return REP_ERR_INVALID;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    if (bound_package[0] == '\0') {
        return REP_ERR_UNAVAILABLE;
    }
    memcpy(copy, key, key_length);
    return REP_OK;
}

static int32_t deadline_arm(uint32_t instance, const char *key, uint32_t key_length, uint32_t delay_ms)
{
    char copy[REP_DEADLINE_KEY_MAX];
    int32_t result = admit(instance, key, key_length, copy);
    if (result != REP_OK) {
        return result;
    }
    if (delay_ms < REP_DEADLINE_DELAY_MIN_MS || delay_ms > REP_DEADLINE_DELAY_MAX_MS) {
        return REP_ERR_INVALID;
    }
    int64_t due = port.clock_us() + (int64_t)delay_ms * 1000;
    roundie_lock(&deadline_lock);
    result = rep4_deadline_arm(table, bound_package, bound_digest, copy, key_length, due);
    roundie_unlock(&deadline_lock);
    if (result == REP_OK) {
        stored_changed(); /* it may have replaced an alarm of the same key */
        reschedule();
    }
    return result;
}

static int32_t deadline_arm_at(uint32_t instance, const char *key, uint32_t key_length, int64_t utc_seconds)
{
    char copy[REP_DEADLINE_KEY_MAX];
    int32_t result = admit(instance, key, key_length, copy);
    if (result != REP_OK) {
        return result;
    }
    int64_t utc = utc_now();
    if (utc < 0) {
        return REP_ERR_UNAVAILABLE;
    }
    if (utc_seconds <= utc || utc_seconds - utc > REP_DEADLINE_DELAY_MAX_MS / 1000U) {
        return REP_ERR_INVALID;
    }
    roundie_lock(&deadline_lock);
    result = rep4_deadline_arm_at(table, bound_package, bound_digest, copy, key_length, utc_seconds);
    roundie_unlock(&deadline_lock);
    if (result == REP_OK) {
        stored_changed();
        reschedule();
    }
    return result;
}

static int32_t deadline_read(uint32_t instance, const char *key, uint32_t key_length, rep_deadline_state_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    char copy[REP_DEADLINE_KEY_MAX];
    int32_t result = admit(instance, key, key_length, copy);
    if (result != REP_OK) {
        return result;
    }
    rep_deadline_state_t state;
    int64_t now = port.clock_us();
    int64_t utc = utc_now();
    roundie_lock(&deadline_lock);
    rep4_deadline_read(table, bound_package, copy, key_length, now, utc, &state);
    roundie_unlock(&deadline_lock);
    int32_t written = rep4_struct_write(out, sizeof(state), &state, sizeof(state));
    return written < 0 ? written : REP_OK;
}

static int32_t deadline_cancel(uint32_t instance, const char *key, uint32_t key_length)
{
    char copy[REP_DEADLINE_KEY_MAX];
    int32_t result = admit(instance, key, key_length, copy);
    if (result != REP_OK) {
        return result;
    }
    roundie_lock(&deadline_lock);
    result = rep4_deadline_cancel(table, bound_package, copy, key_length);
    roundie_unlock(&deadline_lock);
    if (result == REP_OK) {
        stored_changed();
        reschedule();
    }
    return result;
}

static int32_t time_now(uint32_t instance, rep_time_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    rep_time_t value = {sizeof(value), 0, 0, 0, 0, 0};
    uint32_t days = 0;
    uint32_t ms_of_day = 0;
    int64_t utc = 0;
    result = REP_ERR_UNAVAILABLE;
    if (port.wall != NULL && port.wall(&days, &ms_of_day, &utc)) {
        value.flags = REP_TIME_VALID;
        value.days = days;
        value.ms_of_day = ms_of_day;
        value.utc_offset_s = (int32_t)((int64_t)days * 86400 + ms_of_day / 1000U - utc);
        result = REP_OK;
    }
    int32_t written = rep4_struct_write(out, sizeof(value), &value, sizeof(value));
    return written < 0 ? written : result;
}

static const rep_deadline_service_v1_t deadline4_table = {
    {REP_SVC_DEADLINE, 1, 1, sizeof(rep_deadline_service_v1_t), 0},
    deadline_arm,
    deadline_read,
    deadline_cancel,
    deadline_arm_at,
};

static const rep_time_service_v1_t time4_table = {
    {REP_SVC_TIME, 1, 0, sizeof(rep_time_service_v1_t), 0},
    time_now,
};

void roundie_elf_deadline4_configure(const roundie_elf_deadline_port_t *configured,
                                     roundie_deadline_table_t *retained)
{
    if (configured == NULL || configured->clock_us == NULL || retained == NULL || table != NULL) {
        return;
    }
    port = *configured;
    rep4_deadline_load(retained);
    table = retained;
    (void)roundie_elf_service_add(REP_SVC_TIME, 0, 0, &time4_table, NULL);
    (void)roundie_elf_service_add(REP_SVC_DEADLINE, 1, REP_DEADLINE_F_ABSOLUTE, &deadline4_table, NULL);
    reschedule();
}

bool roundie_elf_deadline4_import(const roundie_deadline_store_t *store)
{
    if (table == NULL) {
        return false;
    }
    roundie_lock(&deadline_lock);
    bool imported = rep4_deadline_import(table, store);
    roundie_unlock(&deadline_lock);
    reschedule();
    return imported;
}

void roundie_elf_deadline4_export(roundie_deadline_store_t *store)
{
    memset(store, 0, sizeof(*store));
    if (table == NULL) {
        return;
    }
    roundie_lock(&deadline_lock);
    rep4_deadline_export(table, store);
    roundie_unlock(&deadline_lock);
}

void roundie_elf_deadline4_bind(const char *package, const uint8_t digest[32])
{
    roundie_lock(&deadline_lock);
    bound_package[0] = '\0';
    if (package != NULL && digest != NULL && strlen(package) < sizeof(bound_package)) {
        memcpy(bound_package, package, strlen(package) + 1U);
        memcpy(bound_digest, digest, sizeof(bound_digest));
    }
    roundie_unlock(&deadline_lock);
}

void roundie_elf_deadline4_purge(const char *package, const uint8_t digest[32])
{
    if (table == NULL) {
        return;
    }
    roundie_lock(&deadline_lock);
    rep4_deadline_purge(table, package, digest);
    roundie_unlock(&deadline_lock);
    stored_changed();
    reschedule();
}

int64_t roundie_elf_deadline4_until_us(void)
{
    if (table == NULL) {
        return -1;
    }
    int64_t now = port.clock_us();
    int64_t utc = utc_now();
    roundie_lock(&deadline_lock);
    int64_t until = rep4_deadline_until(table, now, utc);
    roundie_unlock(&deadline_lock);
    return until;
}

void roundie_elf_deadline4_correct(int64_t error_us)
{
    if (table == NULL) {
        return;
    }
    roundie_lock(&deadline_lock);
    rep4_deadline_shift(table, error_us);
    roundie_unlock(&deadline_lock);
    reschedule();
}

bool roundie_elf_deadline4_poll(roundie_deadline_record_t *out, bool *fired_now)
{
    *fired_now = false;
    if (table == NULL) {
        return false;
    }
    int64_t now = port.clock_us();
    roundie_lock(&deadline_lock);
    bool due = now >= poll_due;
    roundie_unlock(&deadline_lock);
    /* The GUI calls this every iteration: the wall clock is read only when the
     * scheduled time has come. */
    int64_t utc = due ? utc_now() : -1;
    roundie_lock(&deadline_lock);
    const roundie_deadline_record_t *record = rep4_deadline_fire(table, now, utc, fired_now);
    if (record != NULL) {
        *out = *record;
    }
    roundie_unlock(&deadline_lock);
    if (*fired_now) {
        ESP_LOGI("deadline", "fired: %s %.*s", out->package, (int)out->key_length, out->key);
        if (port.alert != NULL) {
            port.alert();
        }
        stored_changed();
    }
    /* The timer is one shot: armed again after the poll it caused. */
    if (due) {
        reschedule();
    }
    return record != NULL;
}

void roundie_elf_deadline4_acknowledge(const roundie_deadline_record_t *record)
{
    if (table == NULL) {
        return;
    }
    roundie_lock(&deadline_lock);
    rep4_deadline_acknowledge(table, record);
    roundie_unlock(&deadline_lock);
    stored_changed();
}
