#pragma once
/* ABI 4 handle table (docs/device-services.md section 8.1). Pure logic with
 * no locking and no allocation: the caller serializes access (the manager's
 * runtime lock) and owns the table storage.
 *
 * A handle encodes type:4 | slot:8 | generation:20. The encoding is private
 * to firmware. A handle is valid only when type, slot, generation, owner and
 * state all match. Revoked and expired handles keep their value and owner
 * until the application closes them or its instance ends; closing advances the
 * slot's generation and leaves a tombstone until the slot is reused. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4.h"

#define REP4_HANDLE_SLOTS 32U
#define REP4_HANDLE_GENERATION_BITS 20U
#define REP4_HANDLE_GENERATION_MASK ((UINT32_C(1) << REP4_HANDLE_GENERATION_BITS) - 1U)

/* Resource types; 0 is never used, so a handle is never 0. */
typedef enum {
    REP4_HANDLE_TYPE_TIMER = 1,
    REP4_HANDLE_TYPE_OPERATION = 2,
    REP4_HANDLE_TYPE_SUBSCRIPTION = 3,
    REP4_HANDLE_TYPE_MAX = 15,
} rep4_handle_type_t;

typedef enum {
    REP4_SLOT_FREE = 0,
    REP4_SLOT_OPEN,
    REP4_SLOT_REVOKED,
    REP4_SLOT_EXPIRED,
    REP4_SLOT_RETIRED, /* generation would repeat: unused until reboot */
} rep4_slot_state_t;

typedef struct {
    uint32_t generation;      /* current; the next handle of this slot uses it */
    uint32_t boot_generation; /* seed; reaching it again retires the slot */
    uint32_t owner;           /* instance, while not FREE */
    uint32_t resource;        /* caller's index of the underlying object */
    int32_t final_status;     /* reason while REVOKED or EXPIRED */
    uint16_t service;
    uint8_t type;
    uint8_t state;            /* rep4_slot_state_t */
    uint32_t freed_at;        /* table clock when last freed; least recent reused first */
    /* Tombstone of the last closed handle of this slot, until reuse. */
    bool tombstone;
    uint8_t tombstone_type;
    uint16_t tombstone_service;
    uint32_t tombstone_generation;
    uint32_t tombstone_owner;
    int32_t tombstone_status;
} rep4_handle_slot_t;

typedef struct {
    rep4_handle_slot_t slots[REP4_HANDLE_SLOTS];
    uint32_t clock;
} rep4_handle_table_t;

/* seeds: REP4_HANDLE_SLOTS random values from the boot's random source. */
void rep4_handles_init(rep4_handle_table_t *table, const uint32_t seeds[REP4_HANDLE_SLOTS]);

/* REP_OK with *out set, or REP_ERR_LIMIT when every slot is in use or
 * retired, or REP_ERR_INVALID for a bad argument. */
int32_t rep4_handles_open(rep4_handle_table_t *table, uint32_t owner, rep4_handle_type_t type,
                          uint16_t service, uint32_t resource, rep_handle_t *out);

/* REP_OK with *resource for an OPEN handle of `type`; REP_ERR_UNAVAILABLE
 * for a REVOKED or EXPIRED one; REP_ERR_STALE otherwise (closed, another
 * instance's, wrong type, forged). */
int32_t rep4_handles_lookup(const rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                            rep4_handle_type_t type, uint32_t *resource);

/* System side: an OPEN handle becomes REVOKED or EXPIRED with `reason`. The
 * value stays valid for close and status. REP_ERR_STALE if not OPEN. */
int32_t rep4_handles_revoke(rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                            bool expired, int32_t reason);

/* Closes a handle of `owner`. REP_OK and *was_live true when the handle was
 * OPEN, REVOKED or EXPIRED (the caller then releases *resource); REP_OK and
 * *was_live false for a tombstoned handle (idempotent); REP_ERR_STALE
 * otherwise. */
int32_t rep4_handles_close(rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                           int32_t final_status, uint32_t *resource, bool *was_live);

/* The only call that accepts a tombstoned handle. */
int32_t rep4_handles_status(const rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                            rep_handle_status_t *out);

/* Teardown: the next live handle of `owner`, or false when none is left.
 * The caller closes it and calls again. */
bool rep4_handles_next_owned(const rep4_handle_table_t *table, uint32_t owner, rep_handle_t *out);

/* Live (non-FREE, non-RETIRED) handles of `owner`. */
uint32_t rep4_handles_count(const rep4_handle_table_t *table, uint32_t owner);
