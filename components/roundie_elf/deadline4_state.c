#include <string.h>
#include "deadline4_state.h"

#define TABLE_MAGIC UINT32_C(0x524c4432) /* "RLD2" */
#define STORE_MAGIC UINT32_C(0x524c4131) /* "RLA1" */
#define POLL_US INT64_C(60000000)

/* FNV-1a: detects memory that was not retained and a damaged blob. */
static uint32_t hash_bytes(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t hash = UINT32_C(2166136261);
    for (size_t i = 0; i < size; i++) {
        hash = (hash ^ bytes[i]) * UINT32_C(16777619);
    }
    return hash;
}

static uint32_t checksum(const roundie_deadline_table_t *table)
{
    return hash_bytes(table->record, sizeof(table->record));
}

static void seal(roundie_deadline_table_t *table)
{
    table->magic = TABLE_MAGIC;
    table->checksum = checksum(table);
}

void rep4_deadline_load(roundie_deadline_table_t *table)
{
    if (table->magic != TABLE_MAGIC || table->checksum != checksum(table)) {
        memset(table, 0, sizeof(*table));
        seal(table);
    }
}

static roundie_deadline_record_t *find(const roundie_deadline_table_t *table, const char *package, const char *key,
                                       uint32_t key_length)
{
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        const roundie_deadline_record_t *record = &table->record[i];
        if (record->state != REP_DEADLINE_NONE && record->key_length == key_length &&
            strcmp(record->package, package) == 0 && memcmp(record->key, key, key_length) == 0) {
            return (roundie_deadline_record_t *)record;
        }
    }
    return NULL;
}

static int32_t arm(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32],
                   const char *key, uint32_t key_length, int64_t due_us, int64_t utc_s)
{
    roundie_deadline_record_t *record = find(table, package, key, key_length);
    if (record == NULL) {
        uint32_t owned = 0;
        for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
            if (table->record[i].state == REP_DEADLINE_NONE) {
                record = record != NULL ? record : &table->record[i];
            } else if (strcmp(table->record[i].package, package) == 0) {
                owned++;
            }
        }
        if (record == NULL || owned >= REP_DEADLINE_PER_PACKAGE) {
            return REP_ERR_LIMIT;
        }
    }
    memset(record, 0, sizeof(*record));
    strncpy(record->package, package, sizeof(record->package) - 1U);
    memcpy(record->key, key, key_length);
    record->key_length = key_length;
    memcpy(record->digest, digest, sizeof(record->digest));
    record->due_us = due_us;
    record->utc_s = utc_s;
    record->state = REP_DEADLINE_ARMED;
    seal(table);
    return REP_OK;
}

int32_t rep4_deadline_arm(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32],
                          const char *key, uint32_t key_length, int64_t due_us)
{
    return arm(table, package, digest, key, key_length, due_us, 0);
}

int32_t rep4_deadline_arm_at(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32],
                             const char *key, uint32_t key_length, int64_t utc_s)
{
    return arm(table, package, digest, key, key_length, 0, utc_s);
}

void rep4_deadline_read(const roundie_deadline_table_t *table, const char *package, const char *key,
                        uint32_t key_length, int64_t now_us, int64_t utc_s, rep_deadline_state_t *out)
{
    const roundie_deadline_record_t *record = find(table, package, key, key_length);
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    if (record == NULL) {
        return;
    }
    out->state = record->state;
    out->flags = record->utc_s != 0 ? REP_DEADLINE_STATE_ABSOLUTE : 0;
    if (record->state != REP_DEADLINE_ARMED) {
        return;
    }
    int64_t left_ms = 0;
    if (record->utc_s == 0) {
        left_ms = (record->due_us - now_us + 999) / 1000;
    } else if (utc_s >= 0) {
        left_ms = (record->utc_s - utc_s) * 1000;
    }
    if (left_ms > 0) {
        out->remaining_ms = left_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)left_ms;
    }
}

int32_t rep4_deadline_cancel(roundie_deadline_table_t *table, const char *package, const char *key,
                             uint32_t key_length)
{
    roundie_deadline_record_t *record = find(table, package, key, key_length);
    if (record == NULL || record->state != REP_DEADLINE_ARMED) {
        return REP_ERR_STALE;
    }
    memset(record, 0, sizeof(*record));
    seal(table);
    return REP_OK;
}

void rep4_deadline_purge(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32])
{
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        roundie_deadline_record_t *record = &table->record[i];
        if (record->state != REP_DEADLINE_NONE && strcmp(record->package, package) == 0 &&
            (digest == NULL || memcmp(record->digest, digest, sizeof(record->digest)) != 0)) {
            memset(record, 0, sizeof(*record));
        }
    }
    seal(table);
}

const roundie_deadline_record_t *rep4_deadline_fire(roundie_deadline_table_t *table, int64_t now_us,
                                                    int64_t utc_s, bool *fired_now)
{
    const roundie_deadline_record_t *oldest = NULL;
    *fired_now = false;
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        roundie_deadline_record_t *record = &table->record[i];
        bool due = record->utc_s == 0 ? record->due_us <= now_us : utc_s >= 0 && record->utc_s <= utc_s;
        if (record->state == REP_DEADLINE_ARMED && due) {
            record->state = REP_DEADLINE_FIRED;
            *fired_now = true;
        }
        if (record->state == REP_DEADLINE_FIRED &&
            (oldest == NULL || record->due_us + record->utc_s < oldest->due_us + oldest->utc_s)) {
            oldest = record;
        }
    }
    if (*fired_now) {
        seal(table);
    }
    return oldest;
}

void rep4_deadline_acknowledge(roundie_deadline_table_t *table, const roundie_deadline_record_t *record)
{
    roundie_deadline_record_t *found = find(table, record->package, record->key, record->key_length);
    /* A key armed again since it was shown stays armed. */
    if (found != NULL && found->state == REP_DEADLINE_FIRED) {
        memset(found, 0, sizeof(*found));
        seal(table);
    }
}

int64_t rep4_deadline_delay(const roundie_deadline_table_t *table, int64_t now_us, int64_t utc_s)
{
    int64_t delay = -1;
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        const roundie_deadline_record_t *record = &table->record[i];
        if (record->state != REP_DEADLINE_ARMED) {
            continue;
        }
        int64_t wait = POLL_US;
        if (record->utc_s == 0) {
            wait = record->due_us > now_us ? record->due_us - now_us : 0;
        } else if (utc_s >= 0 && record->utc_s - utc_s < POLL_US / 1000000) {
            wait = record->utc_s > utc_s ? (record->utc_s - utc_s) * 1000000 : 0;
        }
        if (delay < 0 || wait < delay) {
            delay = wait;
        }
    }
    return delay;
}

int64_t rep4_deadline_until(const roundie_deadline_table_t *table, int64_t now_us, int64_t utc_s)
{
    int64_t until = -1;
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        const roundie_deadline_record_t *record = &table->record[i];
        if (record->state != REP_DEADLINE_ARMED || (record->utc_s != 0 && utc_s < 0)) {
            continue;
        }
        int64_t left = record->utc_s == 0 ? record->due_us - now_us : (record->utc_s - utc_s) * 1000000;
        if (left < 0) {
            left = 0;
        }
        if (until < 0 || left < until) {
            until = left;
        }
    }
    return until;
}

void rep4_deadline_shift(roundie_deadline_table_t *table, int64_t shift_us)
{
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        roundie_deadline_record_t *record = &table->record[i];
        if (record->state == REP_DEADLINE_ARMED && record->utc_s == 0) {
            record->due_us += shift_us;
        }
    }
    seal(table);
}

void rep4_deadline_export(const roundie_deadline_table_t *table, roundie_deadline_store_t *store)
{
    memset(store, 0, sizeof(*store));
    store->magic = STORE_MAGIC;
    store->version = ROUNDIE_DEADLINE_STORE_VERSION;
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        const roundie_deadline_record_t *record = &table->record[i];
        if (record->state != REP_DEADLINE_NONE && record->utc_s != 0) {
            store->record[store->count++] = *record;
        }
    }
    store->checksum = hash_bytes(store->record, sizeof(store->record));
}

bool rep4_deadline_import(roundie_deadline_table_t *table, const roundie_deadline_store_t *store)
{
    if (store->magic != STORE_MAGIC || store->version != ROUNDIE_DEADLINE_STORE_VERSION ||
        store->count > ROUNDIE_DEADLINE_RECORDS ||
        store->checksum != hash_bytes(store->record, sizeof(store->record))) {
        return false;
    }
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        if (table->record[i].utc_s != 0) {
            memset(&table->record[i], 0, sizeof(table->record[i]));
        }
    }
    uint32_t next = 0;
    for (uint32_t i = 0; i < store->count; i++) {
        const roundie_deadline_record_t *record = &store->record[i];
        if (record->utc_s <= 0 || record->key_length == 0 || record->key_length > REP_DEADLINE_KEY_MAX ||
            record->package[sizeof(record->package) - 1U] != '\0' ||
            (record->state != REP_DEADLINE_ARMED && record->state != REP_DEADLINE_FIRED)) {
            continue;
        }
        while (next < ROUNDIE_DEADLINE_RECORDS && table->record[next].state != REP_DEADLINE_NONE) {
            next++;
        }
        if (next < ROUNDIE_DEADLINE_RECORDS) {
            table->record[next] = *record;
        }
    }
    seal(table);
    return true;
}
