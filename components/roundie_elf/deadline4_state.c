#include <string.h>
#include "deadline4_state.h"

#define TABLE_MAGIC UINT32_C(0x524c4431) /* "RLD1" */

/* FNV-1a over the records: detects memory that was not retained. */
static uint32_t checksum(const roundie_deadline_table_t *table)
{
    const uint8_t *bytes = (const uint8_t *)table->record;
    uint32_t hash = UINT32_C(2166136261);
    for (size_t i = 0; i < sizeof(table->record); i++) {
        hash = (hash ^ bytes[i]) * UINT32_C(16777619);
    }
    return hash;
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

int32_t rep4_deadline_arm(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32],
                          const char *key, uint32_t key_length, int64_t due_us)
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
    record->state = REP_DEADLINE_ARMED;
    seal(table);
    return REP_OK;
}

void rep4_deadline_read(const roundie_deadline_table_t *table, const char *package, const char *key,
                        uint32_t key_length, int64_t now_us, rep_deadline_state_t *out)
{
    const roundie_deadline_record_t *record = find(table, package, key, key_length);
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    if (record == NULL) {
        return;
    }
    out->state = record->state;
    if (record->state == REP_DEADLINE_ARMED && record->due_us > now_us) {
        out->remaining_ms = (uint32_t)((record->due_us - now_us + 999) / 1000);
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
                                                    bool *fired_now)
{
    const roundie_deadline_record_t *oldest = NULL;
    *fired_now = false;
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        roundie_deadline_record_t *record = &table->record[i];
        if (record->state == REP_DEADLINE_ARMED && record->due_us <= now_us) {
            record->state = REP_DEADLINE_FIRED;
            *fired_now = true;
        }
        if (record->state == REP_DEADLINE_FIRED && (oldest == NULL || record->due_us < oldest->due_us)) {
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

int64_t rep4_deadline_next(const roundie_deadline_table_t *table)
{
    int64_t next = -1;
    for (uint32_t i = 0; i < ROUNDIE_DEADLINE_RECORDS; i++) {
        const roundie_deadline_record_t *record = &table->record[i];
        if (record->state == REP_DEADLINE_ARMED && (next < 0 || record->due_us < next)) {
            next = record->due_us;
        }
    }
    return next;
}
