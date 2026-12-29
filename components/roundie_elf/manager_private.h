#pragma once
#include "roundie_elf.h"
#include "roundie_platform.h"
#include "rep/rep4_storage.h"

/* PSRAM for draw frames per instance, apart from heap_quota_bytes (user
 * decision 2026-12-29). Kconfig sets it on the device; this default serves
 * host builds: two 360 x 360 RGB565 frames, the logical canvas of both boards. */
#ifndef CONFIG_ROUNDIE_REP4_FRAME_QUOTA_BYTES
#define CONFIG_ROUNDIE_REP4_FRAME_QUOTA_BYTES 518400
#endif

/* One persistent system executor; no direct invocation by diagnostics/GUI. */
bool roundie_elf_prepare(void);
void roundie_elf_cancel_prepare(void);
void roundie_elf_bind_executor(roundie_thread_t task);
bool roundie_elf_execute(const uint8_t *bytes, size_t size);
/* Wait hints returned by roundie_elf_step(), in microseconds. 0: a batch
 * used its whole budget with events still ready; the executor yields for at
 * least one tick before the next step. Otherwise the executor may sleep up to
 * the hint, and wakes earlier when roundie_elf_wake() is called.
 *
 * E5b (docs/performance-tracing.md, idle discipline): a hint is the next real
 * deadline (a timer, the clock check, T_ack). WAIT_NONE means none: the
 * executor sleeps until a wake, so every producer of work for it must call
 * roundie_elf_wake() after making that work visible. WAIT_IDLE remains only
 * for progress no wake reports: a UI transition or retirement the GUI task
 * has not finished, while the instance is STOPPING or UNLOADING. */
#define ROUNDIE_ELF_WAIT_SHORT_US 1U
#define ROUNDIE_ELF_WAIT_IDLE_US 10000U
#define ROUNDIE_ELF_WAIT_NONE UINT32_MAX
uint32_t roundie_elf_step(int64_t now_us);
/* Implemented by the executor; any task, never blocks. Called after an event,
 * completion, hold release or control request is posted (section 9.4). */
void roundie_elf_wake(void);
/* Calls the worker wake set by roundie_elf_set_worker_wake(), if any. Any
 * task, no lock held. */
void roundie_elf_worker_wake(void);
/* ABI 4 storage service v1 (storage4.c): its table and its job slots, each
 * one admitted operation from submission until its result is released. */
#define ROUNDIE_ELF_STORAGE4_JOBS 4U
#include "sdkconfig.h"
#ifndef CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES
#define CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES 65536
#endif
#ifndef CONFIG_ROUNDIE_REP4_STORAGE_FILES
#define CONFIG_ROUNDIE_REP4_STORAGE_FILES 16
#endif
extern const rep_storage_service_v1_t roundie_elf_storage4_table;
void roundie_elf_storage4_released(uint32_t token); /* its released hook */
/* Timing of the slowest storage job (submission to completion) since the
 * last call, which resets it. Measurement only; read after the session's
 * jobs have finished (the worker writes it without a lock). */
typedef struct {
    int64_t total_us; /* submission to completion */
    int64_t wait_us;  /* queued until the worker took it */
    int64_t scan_us;  /* usage scan of a write */
    int64_t run_us;   /* the worker's run, the scan included */
    uint32_t files;   /* files the scan counted */
    uint32_t kind;
} roundie_elf_storage4_timing_t;
void roundie_elf_storage4_slowest(roundie_elf_storage4_timing_t *out);
/* ABI 4 power service v1 (power4.c). */
#include "roundie_elf_power.h"
#include "rep/rep4_power.h"
extern const rep_power_service_v1_t roundie_elf_power4_table;
/* Manager to power4: an ABI 4 instance begins. Called outside the runtime
 * lock. Its leases end in the service's on_stop and on_suspend hooks. */
void roundie_elf_power4_begin(uint32_t instance);
/* ABI 4 display service v1 (display4.c). */
#include "rep/rep4_display.h"
extern const rep_display_service_v1_t roundie_elf_display4_table;
/* ABI 4 time and deadline services v1 (deadline4.c). */
#include "rep/rep4_deadline.h"
#include "rep/rep4_time.h"
#include "roundie_elf_deadline.h"
/* ABI 4 random service v1 (random4.c). */
#include "rep/rep4_random.h"
/* ABI 4 motion service v1 (motion4.c). The sensor stops while the instance
 * is suspended (its on_suspend and on_resume hooks). */
#include "rep/rep4_motion.h"
extern const rep_motion_service_v1_t roundie_elf_motion4_table;
/* ABI 4 input service v1 (input4.c). A gesture in progress is cancelled
 * at suspend. */
#include "rep/rep4_input.h"
extern const rep_input_service_v1_t roundie_elf_input4_table;
/* ABI 4 ui service v1 (ui4.c). The view hides at suspend and goes at stop. */
#include "rep/rep4_ui.h"
extern const rep_ui_service_v1_t roundie_elf_ui4_table;
/* draw's canvas_attach: REP_OK when `widget` is a CANVAS widget of the
 * caller's open view, with its size; REP_ERR_STALE when it is not the
 * caller's widget, REP_ERR_INVALID for another type. */
int32_t roundie_elf_ui4_canvas(uint32_t instance, uint32_t widget, uint16_t *width, uint16_t *height);
/* ui's view_open: whether a draw canvas holds the whole view (widget 0). */
bool roundie_elf_draw4_covers_view(void);
/* ABI 4 draw service v1 (draw4.c). Frames are freed in its ended hook. */
#include "rep/rep4_draw.h"
extern const rep_draw_service_v1_t roundie_elf_draw4_table;
/* ABI 4 audio_out service v1 (audio4.c). Its hooks end the instance's
 * session (REP_AUDIO_OUT_END_STOPPED, _SUSPENDED) without waiting. */
#include "rep/rep4_audio_out.h"
extern const rep_audio_out_service_v1_t roundie_elf_audio4_table;
/* ABI 4 audio_in service v1 (audio_in4.c). As audio_out, with
 * REP_AUDIO_IN_END_*. */
#include "rep/rep4_audio_in.h"
extern const rep_audio_in_service_v1_t roundie_elf_audio_in4_table;
/* Lifecycle hooks of an ABI 4 service (EABI-F D1). Any may be NULL. The
 * manager calls them on the executor, outside the runtime lock, service by
 * service in the order the services were added (storage first, then the
 * order of the boot configuration), the same order for every hook:
 *   on_stop     the instance stops: after the core closed its handles, before
 *               the application's stop callback; sessions and leases end
 *               with the service's STOPPED reason;
 *   on_suspend  after the application's suspend callback and the cleared
 *               queue, before the core holds completions; sessions and
 *               leases end with the service's SUSPENDED reason;
 *   on_resume   after the core resumed, before the application's resume
 *               callback;
 *   released    a finished operation of this service is freed (its result
 *               may be dropped); the token is the operation's;
 *   ended       the instance ended: after on_destroy, the last application
 *               code, and after every hold was released (section 8.4 step
 *               8); memory lent to the instance is freed here.
 * None may wait for the application or call back into it. */
typedef struct {
    void (*on_stop)(void);
    void (*on_suspend)(void);
    void (*on_resume)(void);
    void (*released)(uint32_t token);
    void (*ended)(void);
} roundie_elf_service_ops_t;
/* Once at boot, before any application: a configured service (power,
 * display) joins the contracts this firmware offers, with its hooks (ops
 * may be NULL; it must outlive the firmware). False when the table is full,
 * the service is already there, or an application has run. */
bool roundie_elf_service_add(uint16_t service, uint16_t minor, uint32_t features, const void *table,
                             const roundie_elf_service_ops_t *ops);
/* The same for a service the application may use only with `permission`
 * (REP_PERMISSION_*, section 7.2): service_get returns REP_ERR_DENIED without it. */
bool roundie_elf_service_add_permitted(uint16_t service, uint16_t minor, uint32_t features, uint32_t permission,
                                       const void *table, const roundie_elf_service_ops_t *ops);
/* An operation still RUNNING: begun and neither finished, cancelled nor
 * detached (its handle closed or the instance stopped). Any task. */
bool roundie_elf_op_running(uint32_t token);
/* REP_ERR_INVALID unless `instance` is the running caller, REP_ERR_STOPPING
 * once it stops, else REP_OK: checked before a service's own policy, so a
 * stopping instance is always told so. */
int32_t roundie_elf_caller_check(uint32_t instance);
/* Subscriptions (section 8.2) for services outside the manager. open: only
 * from the instance's callback; REP_ERR_STOPPING, REP_ERR_LIMIT as
 * rep4_core_sub_open. post: any task; posts to every open subscription of
 * service and topic and wakes the executor. post_handle: the one
 * subscription. */
int32_t roundie_elf_sub_open(uint32_t instance, uint16_t service, uint16_t topic, rep_handle_t *out);
void roundie_elf_sub_post(uint16_t service, uint16_t topic, const rep_event_v4_t *event);
void roundie_elf_sub_post_handle(rep_handle_t handle, const rep_event_v4_t *event);
/* The same posts and roundie_elf_op_finish() without waking the executor,
 * for a caller inside its own critical section: a FreeRTOS call (the wake is
 * a semaphore give) must not be made in one (ESP-IDF freertos_idf.rst). Each
 * returns whether the executor needs a wake (true; for finish, REP_OK); the
 * caller then calls roundie_elf_wake() after its unlock. Posting under the
 * caller's lock keeps its ordering (lock order: the service's lock, then the
 * runtime lock). */
bool roundie_elf_sub_post_deferred(uint16_t service, uint16_t topic, const rep_event_v4_t *event);
bool roundie_elf_sub_post_handle_deferred(rep_handle_t handle, const rep_event_v4_t *event);
int32_t roundie_elf_op_finish_deferred(uint32_t token, int32_t result, uint32_t revision, const void *payload,
                                       uint32_t length);
/* Open subscriptions of service and topic (any task). */
uint32_t roundie_elf_sub_count(uint16_t service, uint16_t topic);
/* An output struct of the calling instance: aligned, writable, its first word
 * the caller's size (section 4.3). */
bool roundie_elf_struct_output(uint32_t instance, void *pointer);
bool roundie_elf_input_busy(void);
