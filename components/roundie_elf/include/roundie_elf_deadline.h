/* System side of the ABI 4 time and deadline services (deadline4.c). */
#ifndef ROUNDIE_ELF_DEADLINE_H
#define ROUNDIE_ELF_DEADLINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ROUNDIE_DEADLINE_RECORDS 8U
#define ROUNDIE_DEADLINE_PACKAGE_MAX 64U

typedef struct {
    uint32_t state; /* REP_DEADLINE_NONE (free), ARMED or FIRED */
    uint32_t key_length;
    char package[ROUNDIE_DEADLINE_PACKAGE_MAX];
    char key[16];
    uint8_t digest[32];
    int64_t due_us; /* relative: on the retained clock */
    int64_t utc_s;  /* wall-clock alarm: seconds since 1970 UTC; 0: relative */
} roundie_deadline_record_t;

#define ROUNDIE_DEADLINE_STORE_VERSION 1U

/* The wall-clock alarms as stored in flash (the owner's NVS blob). A new
 * layout takes a new version; an unknown one is ignored, not overwritten
 * until an application or the user changes an alarm. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t checksum;
    uint32_t count;
    roundie_deadline_record_t record[ROUNDIE_DEADLINE_RECORDS];
} roundie_deadline_store_t;

/* Retained across a software restart by its owner (RTC no-init memory);
 * configure() discards it when the magic or checksum does not match. */
typedef struct {
    uint32_t magic;
    uint32_t checksum;
    roundie_deadline_record_t record[ROUNDIE_DEADLINE_RECORDS];
} roundie_deadline_table_t;

typedef struct {
    /* Monotonic microseconds that continue across a software restart. */
    int64_t (*clock_us)(void);
    /* Optional: call roundie_elf_deadline4_poll() again in `delay_us`
     * (negative: nothing is armed). Any task. */
    void (*schedule)(int64_t delay_us);
    /* Local wall time for the time service; NULL or false: unavailable. */
    bool (*wall)(uint32_t *days, uint32_t *ms_of_day, int64_t *utc_seconds);
    /* Optional: the system's alert sound when a deadline fires (GUI task,
     * must not block). */
    void (*alert)(void);
    /* Optional: the stored alarms changed; store
     * roundie_elf_deadline4_export() soon (any task, must not block). */
    void (*changed)(void);
} roundie_elf_deadline_port_t;

/* Once, before the runtime starts: registers both services. */
void roundie_elf_deadline4_configure(const roundie_elf_deadline_port_t *port, roundie_deadline_table_t *table);
/* Once, after configure(): the alarms stored before the last start. False
 * for a blob of another version or a damaged one. */
bool roundie_elf_deadline4_import(const roundie_deadline_store_t *store);
void roundie_elf_deadline4_export(roundie_deadline_store_t *store);
/* The package of the instance launched next (NULL: none). */
void roundie_elf_deadline4_bind(const char *package, const uint8_t digest[32]);
/* The package was removed (digest NULL) or replaced: drops its records
 * whose digest differs. */
void roundie_elf_deadline4_purge(const char *package, const uint8_t digest[32]);
/* Microseconds until the next armed deadline or alarm is due, or -1: a light
 * sleep must wake by then. An alarm does not count while the time is unknown
 * (it could not fire). */
int64_t roundie_elf_deadline4_until_us(void);
/* The sleep clock (the port's clock_us) ran `error_us` fast during a light
 * sleep: relative deadlines move so that they fire after the real time. */
void roundie_elf_deadline4_correct(int64_t error_us);
/* GUI task: fires what is due. Returns the oldest unacknowledged FIRED record
 * (copied) and whether it fired in this call; false without one. */
bool roundie_elf_deadline4_poll(roundie_deadline_record_t *out, bool *fired_now);
/* GUI task: the user acknowledged the record poll() returned. */
void roundie_elf_deadline4_acknowledge(const roundie_deadline_record_t *record);

#endif
