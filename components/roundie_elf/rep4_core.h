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
 * - timer_set re-arms, changes or disarms a timer in place, keeping its handle;
 * - an operation (section 8.2) is a handle of type OPERATION with one reserved
 *   TERMINAL record and a system token that outlives the handle: workers name
 *   the operation by token, so a DETACHED operation can still finish.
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
/* Operations, each with one TERMINAL record (limits.max_operations bounds both). */
#define REP4_OP_SLOTS REP4_EVENT_RECORDS

/* Section 8.2. RETIRED: the completion was delivered; the service keeps the
 * results for the application until it closes the handle. DETACHED: no handle
 * (closed, the instance stopped, or submitted during teardown) while a worker
 * still owns the operation; it ends with no delivery and the service frees its
 * buffers. A detached operation still runs unless it was cancelled before it
 * was detached: the service decides whether work nobody will read is worth
 * doing (section 8.3). */
typedef enum {
    REP4_OP_FREE = 0,
    REP4_OP_PENDING,
    REP4_OP_RUNNING,
    REP4_OP_CANCEL_REQUESTED,
    REP4_OP_READY,
    REP4_OP_RETIRED,
    REP4_OP_DETACHED,
} rep4_op_state_t;

typedef struct {
    uint8_t state;        /* rep4_op_state_t */
    uint16_t service;
    uint32_t token;       /* system name of the operation, never 0, never reused */
    uint32_t instance;
    rep_handle_t handle;  /* 0 once DETACHED */
    uint32_t record;      /* TERMINAL record while PENDING..READY */
    bool cancelled;       /* DETACHED: cancellation was requested before */
    bool begun;           /* DETACHED: a worker has begun it */
} rep4_op_t;

typedef struct {
    uint16_t service;
    uint32_t token;
} rep4_released_t;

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

/* Section 8.2 subscription: a handle of a service with one STATE record that
 * holds the latest update of one topic (e.g. power: battery). */
#define REP4_SUB_SLOTS 8U
typedef struct {
    bool open;
    uint16_t service;
    uint16_t topic;
    rep_handle_t handle;
    uint32_t record;      /* STATE record in the event queue */
} rep4_sub_t;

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
    rep4_sub_t subs[REP4_SUB_SLOTS];
    rep4_op_t ops[REP4_OP_SLOTS]; /* across instances: DETACHED ones outlive theirs */
    uint32_t op_serial;
    rep4_released_t released[REP4_OP_SLOTS]; /* finished operations freed, not yet taken */
    uint32_t released_count;
    /* Totals since boot, never reset. */
    uint32_t admission_refused; /* REP_ERR_LIMIT at a quota or full table: expected */
    uint32_t leaked;            /* owned by an instance after its stop: never expected */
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
/* The same check against a service table, with no core state: for package
 * installation, which does not run on the executor. */
int32_t rep4_check_services(const rep4_service_t *services, uint32_t service_count,
                            const roundie_elf_manifest_t *manifest, uint32_t *service);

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

/* Operations (section 8.2). Executor side, in a callback of the instance:
 * submit reserves the handle and the TERMINAL record (REP_ERR_LIMIT, nothing
 * reserved, when either is exhausted; REP_ERR_STOPPING after LP1) and returns
 * the token the service gives its worker. */
int32_t rep4_core_op_submit(rep4_core_t *core, uint16_t service, rep_handle_t *out, uint32_t *token);

/* Section 8.3: an operation submitted during teardown (on_stop, on_destroy),
 * only while STOPPING: DETACHED from the start, with no handle and no TERMINAL
 * record. REP_ERR_STOPPING in any other phase; REP_ERR_LIMIT when the table is
 * full. */
int32_t rep4_core_op_submit_detached(rep4_core_t *core, uint16_t service, uint32_t *token);

/* Application cancel: PENDING or RUNNING becomes CANCEL_REQUESTED; REP_OK in
 * every later state too (the completion is still delivered once).
 * REP_ERR_STALE for anything but a live operation of `service`. */
int32_t rep4_core_op_cancel(rep4_core_t *core, uint16_t service, rep_handle_t handle);

/* The token and state of a live operation handle of `service`, for the
 * service's result calls. REP_ERR_STALE otherwise. */
int32_t rep4_core_op_find(const rep4_core_t *core, uint16_t service, rep_handle_t handle, uint32_t *token,
                          rep4_op_state_t *state);

/* Worker side (any task, under the runtime lock). begin: PENDING becomes
 * RUNNING (REP_OK, *detached false); a DETACHED operation not begun before
 * and not cancelled is begun (REP_OK, *detached true: nobody will read its
 * result). REP_ERR_CANCELLED when cancel was requested first, REP_ERR_STALE
 * for an unknown token or one already begun. */
int32_t rep4_core_op_begin(rep4_core_t *core, uint32_t token, bool *detached);

/* True when the worker should stop early: cancel requested (also before it
 * was detached) or the operation is gone. */
bool rep4_core_op_should_stop(const rep4_core_t *core, uint32_t token);

/* The first terminal transition wins. PENDING, RUNNING or CANCEL_REQUESTED
 * become READY and the completion (REP_EVENT_COMPLETED with status, revision
 * and a service payload of at most REP_EVENT_DATA_SIZE bytes) is posted:
 * REP_OK, the service keeps its results until the operation is freed.
 * DETACHED: the slot is freed and REP_ERR_STOPPING tells the worker to free
 * its buffers now. REP_ERR_STALE for a token already finished or unknown;
 * REP_ERR_INVALID for a payload that is too long (nothing changes). */
int32_t rep4_core_op_finish(rep4_core_t *core, uint32_t token, int32_t status, uint32_t revision,
                            const void *payload, uint32_t length, int64_t now_us);

/* REP4_OP_FREE once the operation no longer exists: the service may then free
 * whatever it kept for the token. */
rep4_op_state_t rep4_core_op_state(const rep4_core_t *core, uint32_t token);

/* Moves out the finished operations freed since the last call (closed, or
 * retired at stop), so their services free the results outside the lock.
 * Returns how many were written; at most REP4_OP_SLOTS can be pending. */
uint32_t rep4_core_take_released(rep4_core_t *core, rep4_released_t *out, uint32_t capacity);

/* Operations not FREE, of any instance (DETACHED ones included). */
uint32_t rep4_core_op_count(const rep4_core_t *core);

/* Idempotent: REP_OK for a live handle and for its tombstone, REP_ERR_STALE
 * otherwise. Closing a timer discards its undelivered tick. Closing an
 * operation before it is READY detaches it (no delivery); afterwards it frees
 * it. */
int32_t rep4_core_handle_close(rep4_core_t *core, rep_handle_t handle);
int32_t rep4_core_handle_status(const rep4_core_t *core, rep_handle_t handle, rep_handle_status_t *out);

/* Opens a subscription of `service` to `topic` for the instance: REP_OK and
 * *out, REP_ERR_STOPPING from STOPPING on or without an instance,
 * REP_ERR_LIMIT when no subscription slot, STATE record or handle is free. */
int32_t rep4_core_sub_open(rep4_core_t *core, uint16_t service, uint16_t topic, rep_handle_t *out);

/* Posts `event` (service, kind, payload; the handle is filled in) as the
 * latest state of every open subscription of service and topic; an
 * undelivered update is replaced (F_COALESCED). While SUSPENDED it waits and
 * is delivered with F_GAP after resume. Returns the subscriptions posted to. */
uint32_t rep4_core_sub_post(rep4_core_t *core, uint16_t service, uint16_t topic, const rep_event_v4_t *event);

/* As rep4_core_sub_post, to the one open subscription `handle`: REP_OK, or
 * REP_ERR_STALE when it is not an open subscription of the instance. */
int32_t rep4_core_sub_post_handle(rep4_core_t *core, rep_handle_t handle, const rep_event_v4_t *event);

/* Open subscriptions of service and topic (any phase but IDLE). */
uint32_t rep4_core_sub_count(const rep4_core_t *core, uint16_t service, uint16_t topic);

/* Posts due timer ticks; nothing unless ACTIVE. */
void rep4_core_tick(rep4_core_t *core, int64_t now_us);

/* Microseconds from now_us until the earliest armed timer is due (0 when one
 * is due already), or UINT32_MAX when none is armed or the instance is not
 * ACTIVE. Lets the executor sleep until then (section 9.4). */
uint32_t rep4_core_until_due(const rep4_core_t *core, int64_t now_us);

/* The next event to deliver, or false (nothing pending, or not ACTIVE). */
bool rep4_core_next(rep4_core_t *core, rep_event_v4_t *out);

void rep4_core_suspend(rep4_core_t *core);
void rep4_core_resume(rep4_core_t *core, int64_t now_us);

/* Section 8.4 steps 1, 3 and 4: STOPPING, every handle of the instance
 * closed with REP_ERR_STOPPING, unfinished operations DETACHED (an operation
 * the application cancelled stays cancelled; the others may finish, section
 * 8.3), finished ones freed, event queue cleared. Returns the handles closed. */
uint32_t rep4_core_stop(rep4_core_t *core);

/* After unload: no instance. */
void rep4_core_end(rep4_core_t *core);
