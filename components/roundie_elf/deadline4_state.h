/* Pure part of the deadline service: the retained table. Host testable. */
#ifndef ROUNDIE_ELF_DEADLINE4_STATE_H
#define ROUNDIE_ELF_DEADLINE4_STATE_H

#include "rep/rep4_deadline.h"
#include "roundie_elf_deadline.h"

/* Clears a table whose magic or checksum is wrong. */
void rep4_deadline_load(roundie_deadline_table_t *table);
int32_t rep4_deadline_arm(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32],
                          const char *key, uint32_t key_length, int64_t due_us);
int32_t rep4_deadline_arm_at(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32],
                             const char *key, uint32_t key_length, int64_t utc_s);
/* `utc_s` is the current UTC time, negative while unknown. */
void rep4_deadline_read(const roundie_deadline_table_t *table, const char *package, const char *key,
                        uint32_t key_length, int64_t now_us, int64_t utc_s, rep_deadline_state_t *out);
int32_t rep4_deadline_cancel(roundie_deadline_table_t *table, const char *package, const char *key,
                             uint32_t key_length);
void rep4_deadline_purge(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32]);
/* Marks every due record FIRED; returns the record with the earliest due time
 * among the FIRED ones (NULL: none) and whether any fired now. */
const roundie_deadline_record_t *rep4_deadline_fire(roundie_deadline_table_t *table, int64_t now_us,
                                                    int64_t utc_s, bool *fired_now);
void rep4_deadline_acknowledge(roundie_deadline_table_t *table, const roundie_deadline_record_t *record);
/* Microseconds until the owner should poll again, or -1 with nothing armed.
 * A wall-clock alarm is looked at least every minute (the time may change). */
int64_t rep4_deadline_delay(const roundie_deadline_table_t *table, int64_t now_us, int64_t utc_s);
/* Microseconds until the earliest armed record is due (0: overdue), or -1.
 * Unlike delay(), never capped: the limit of a sleep. */
int64_t rep4_deadline_until(const roundie_deadline_table_t *table, int64_t now_us, int64_t utc_s);
/* Moves every armed relative deadline by `shift_us` of the retained clock,
 * after it was found to have run fast (positive) or slow. */
void rep4_deadline_shift(roundie_deadline_table_t *table, int64_t shift_us);
void rep4_deadline_export(const roundie_deadline_table_t *table, roundie_deadline_store_t *store);
/* Replaces the table's wall-clock alarms with the store's; false (table
 * unchanged) when the store is not a valid version 1 blob. */
bool rep4_deadline_import(roundie_deadline_table_t *table, const roundie_deadline_store_t *store);

#endif
