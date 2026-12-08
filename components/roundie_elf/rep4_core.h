#pragma once
/* ABI 4 core v1 runtime state (docs/device-services.md sections 3.3, 5, 8,
 * 9 and 12.1). Pure logic with no locking, no allocation and no clock of its
 * own: every function takes the time it needs. The manager calls it only on
 * the Application Executor, after checking the caller (owner, instance,
 * pointer ranges), and maps results to the core v1 table.
 *
 * Decisions recorded in docs/device-services.md section 12.1:
 * - a timer is a handle of type TIMER with one reserved STATE record;
 *   REP_CORE_EVENT_TIMER carries the number of expirations not yet delivered;
 * - a fired one-shot timer stays OPEN and idle until the application closes it;
 * - at suspend timers pause; at resume a periodic timer restarts its phase and
 *   a one-shot that came due fires once with F_GAP;
 * - timer_set re-arms, changes or disarms a timer in place, keeping its handle.
 *
 * The configurable limits (timer quota and minimum period, heap quota,
 * allocation alignment, callback budget) come from the caller at init and are
 * reported by limits(); nothing here fixes their values (section 9.5). */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4.h"
#include "rep4_events.h"
#include "rep4_handles.h"
#include "roundie_elf_manifest.h"

/* Storage for timers; the runtime quota (limits.timer_quota) is at most this. */
#define REP4_TIMER_SLOTS 16U

/* One contract the firmware implements. */
typedef struct {
    uint16_t service;
    uint16_t major;
    uint16_t minor;
    uint16_t state;       /* REP_SVC_PRESENT or REP_SVC_UNAVAILABLE */
    uint16_t reason;      /* with REP_SVC_UNAVAILABLE */
    uint16_t reserved;
    uint32_t permission;  /* REP_PERMISSION_* the application must hold, or 0 */
    uint32_t features[2];
    const void *table;
} rep4_service_t;

typedef enum {
    REP4_PHASE_IDLE = 0,  /* no ABI 4 instance */
    REP4_PHASE_ACTIVE,
    REP4_PHASE_SUSPENDED,
    REP4_PHASE_STOPPING,  /* section 8.4 LP1 passed: new resources refused */
} rep4_phase_t;

typedef struct {
    bool open;
    bool running;         /* false: one-shot fired */
    bool one_shot;
    rep_handle_t handle;
    uint32_t record;      /* STATE record in the event queue */
    uint32_t period_us;
    uint32_t pending;     /* expirations posted and not yet delivered */
    int64_t due_us;
} rep4_timer_t;

typedef struct {
    const rep4_service_t *services;
    uint32_t service_count;
    rep4_handle_table_t handles; /* across instances, for stale detection */
    uint32_t instance;
    uint8_t phase;               /* rep4_phase_t */
    roundie_elf_manifest_t manifest;
    rep4_event_queue_t events;
    rep_limits_t limits;
    rep4_timer_t timers[REP4_TIMER_SLOTS];
} rep4_core_t;

/* Once per boot. `services` must outlive the core. From `limits` the core
 * takes timer_quota (clamped to 1..REP4_TIMER_SLOTS), timer_min_period_us
 * (at least 1), heap_quota_bytes, alloc_alignment and callback_budget_us; it
 * sets the capacities it owns (events, records, handles) itself. */
void rep4_core_init(rep4_core_t *core, const rep4_service_t *services, uint32_t service_count,
                    const uint32_t seeds[REP4_HANDLE_SLOTS], const rep_limits_t *limits);

/* Launch check (section 3.5): every REQUIRED declaration names a contract the
 * firmware implements (major, at least min_minor, every required feature bit)
 * and holds its permission. REP_OK, or REP_ERR_UNSUPPORTED / REP_ERR_DENIED
 * with *service set to the first failing declaration. A service that is
 * implemented but UNAVAILABLE does not fail the launch. */
int32_t rep4_core_check_manifest(const rep4_core_t *core, const roundie_elf_manifest_t *manifest,
                                 uint32_t *service);

/* A new instance: phase ACTIVE, no timers, an empty event queue. */
void rep4_core_begin(rep4_core_t *core, uint32_t instance, const roundie_elf_manifest_t *manifest);

/* Full-size results; the caller applies the output struct rule. */
void rep4_core_service_info(const rep4_core_t *core, uint32_t service, rep_service_info_t *out);
void rep4_core_limits(const rep4_core_t *core, rep_limits_t *out);

/* Section 3.3, precedence UNSUPPORTED, DENIED, UNAVAILABLE. */
int32_t rep4_core_service_get(const rep4_core_t *core, uint32_t service, uint32_t major,
                              uint32_t min_minor, const void **table);

/* REP_ERR_STOPPING after LP1; REP_ERR_INVALID for unknown flags or a period
 * below the minimum; REP_ERR_LIMIT when the quota, the event records or the
 * handle table is exhausted (nothing is left reserved). */
int32_t rep4_core_timer_start(rep4_core_t *core, int64_t now_us, uint32_t period_us, uint32_t flags,
                              rep_handle_t *out);

/* Re-arms a live timer of the instance in place: new period and flags, due one
 * period from now, undelivered expirations discarded. period_us 0 disarms it
 * (it stays open). REP_ERR_STALE for anything but a live timer handle of the
 * instance, otherwise the errors of timer_start. */
int32_t rep4_core_timer_set(rep4_core_t *core, int64_t now_us, rep_handle_t handle, uint32_t period_us,
                            uint32_t flags);

/* Idempotent: REP_OK for a live handle and for its tombstone, REP_ERR_STALE
 * otherwise. Closing a timer discards its undelivered tick. */
int32_t rep4_core_handle_close(rep4_core_t *core, rep_handle_t handle);
int32_t rep4_core_handle_status(const rep4_core_t *core, rep_handle_t handle, rep_handle_status_t *out);

/* Posts due timer ticks; nothing unless ACTIVE. */
void rep4_core_tick(rep4_core_t *core, int64_t now_us);

/* The next event to deliver, or false (nothing pending, or not ACTIVE). */
bool rep4_core_next(rep4_core_t *core, rep_event_v4_t *out);

void rep4_core_suspend(rep4_core_t *core);
void rep4_core_resume(rep4_core_t *core, int64_t now_us);

/* Section 8.4 steps 1 and 3: STOPPING, every handle of the instance closed
 * with REP_ERR_STOPPING, event queue cleared. Returns the handles closed. */
uint32_t rep4_core_stop(rep4_core_t *core);

/* After unload: no instance. */
void rep4_core_end(rep4_core_t *core);
