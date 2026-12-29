/* Pure part of the deadline service: the retained table. Host testable. */
#ifndef ROUNDIE_ELF_DEADLINE4_STATE_H
#define ROUNDIE_ELF_DEADLINE4_STATE_H

#include "rep/rep4_deadline.h"
#include "roundie_elf_deadline.h"

/* Clears a table whose magic or checksum is wrong. */
void rep4_deadline_load(roundie_deadline_table_t *table);
int32_t rep4_deadline_arm(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32],
                          const char *key, uint32_t key_length, int64_t due_us);
void rep4_deadline_read(const roundie_deadline_table_t *table, const char *package, const char *key,
                        uint32_t key_length, int64_t now_us, rep_deadline_state_t *out);
int32_t rep4_deadline_cancel(roundie_deadline_table_t *table, const char *package, const char *key,
                             uint32_t key_length);
void rep4_deadline_purge(roundie_deadline_table_t *table, const char *package, const uint8_t digest[32]);
/* Marks every due record FIRED; returns the record with the earliest due time
 * among the FIRED ones (NULL: none) and whether any fired now. */
const roundie_deadline_record_t *rep4_deadline_fire(roundie_deadline_table_t *table, int64_t now_us,
                                                    bool *fired_now);
void rep4_deadline_acknowledge(roundie_deadline_table_t *table, const roundie_deadline_record_t *record);
/* The earliest armed due time, or -1. */
int64_t rep4_deadline_next(const roundie_deadline_table_t *table);

#endif
