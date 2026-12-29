#pragma once
/* Pure lease policy of the ABI 4 power service, minor 1 (docs/device-services.md
 * section 11, rep/rep4_power.h). No locks, no time source, no core: power4.c
 * holds the lock, submits and finishes the operations that carry the handles. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4_power.h"

#define REP4_LEASE_KINDS 2U

typedef struct {
    uint32_t token;      /* operation token; 0 = free */
    rep_handle_t handle;
    uint32_t instance;
    uint8_t value;       /* brightness percent; 0 for keep-on */
    int64_t acquired_us;
    int64_t renewed_us;
} rep4_lease_t;

typedef struct {
    rep4_lease_t leases[REP4_LEASE_KINDS]; /* index: kind - 1 */
    uint32_t instance;     /* the instance `denied` belongs to */
    uint32_t denied;       /* bit (1 << kind): revoked by the user for this instance */
    int64_t last_input_us; /* last touch or button */
    bool user_known;
    uint8_t user_brightness;
} rep4_leases_t;

typedef struct {
    uint32_t index;  /* kind - 1 */
    int32_t status;  /* REP_ERR_TIMEOUT or REP_ERR_UNAVAILABLE */
    uint16_t reason; /* REP_POWER_LEASE_* */
} rep4_lease_end_t;

typedef struct {
    bool keep_on;
    bool brightness_set;
    uint8_t brightness;
} rep4_lease_effects_t;

/* A new instance starts: the user's revocations of the previous one no
 * longer apply. */
void rep4_lease_begin(rep4_leases_t *leases, uint32_t instance);
/* Whether `instance` may take `kind` with `value` now: REP_OK,
 * REP_ERR_INVALID (kind or value), REP_ERR_UNSUPPORTED (no feature bit),
 * REP_ERR_BUSY (held), REP_ERR_DENIED (user revoked it for this instance),
 * REP_ERR_UNAVAILABLE (battery). battery_flags: the reported REP_POWER_*
 * flags, 0 without a reading. */
int32_t rep4_lease_admit(rep4_leases_t *leases, uint32_t instance, uint32_t kind, uint32_t value,
                         uint32_t features, uint32_t battery_flags);
void rep4_lease_grant(rep4_leases_t *leases, uint32_t instance, uint32_t kind, uint32_t value, uint32_t token,
                      rep_handle_t handle, int64_t now_us);
/* REP_OK, or REP_ERR_STALE for no live lease of the instance with `handle`. */
int32_t rep4_lease_renew(rep4_leases_t *leases, uint32_t instance, rep_handle_t handle, int64_t now_us);
/* When the lease at `index` ends unless renewed (grant period, capped). */
int64_t rep4_lease_deadline(const rep4_leases_t *leases, uint32_t index);
void rep4_lease_input(rep4_leases_t *leases, int64_t now_us);
/* User revocation of the kinds in `kinds` (bits 1 << kind): denied for the
 * rest of the current instance. Writes the held ones to ends; returns how many. */
uint32_t rep4_lease_user(rep4_leases_t *leases, uint32_t kinds, rep4_lease_end_t ends[REP4_LEASE_KINDS]);
/* The user's brightness, sampled every GUI iteration: a change revokes a
 * brightness lease (into ends) like rep4_lease_user. */
uint32_t rep4_lease_user_brightness(rep4_leases_t *leases, uint8_t percent,
                                    rep4_lease_end_t ends[REP4_LEASE_KINDS]);
/* Leases that end now by expiry or battery; returns how many. */
uint32_t rep4_lease_due(const rep4_leases_t *leases, int64_t now_us, uint32_t battery_flags,
                        rep4_lease_end_t ends[REP4_LEASE_KINDS]);
/* Every held lease, with one reason (suspend, stop). */
uint32_t rep4_lease_all(const rep4_leases_t *leases, int32_t status, uint16_t reason,
                        rep4_lease_end_t ends[REP4_LEASE_KINDS]);
void rep4_lease_clear(rep4_leases_t *leases, uint32_t index);
void rep4_lease_effects(const rep4_leases_t *leases, uint32_t battery_flags, uint8_t user_brightness,
                        rep4_lease_effects_t *out);
void rep4_lease_end_payload(uint32_t index, uint16_t reason, rep_power_lease_end_t *out);
