#include "rep4_core.h"
#include <stddef.h>
#include <string.h>

static const rep4_service_t *find_service(const rep4_core_t *core, uint32_t service, uint32_t major)
{
    for (uint32_t i = 0; i < core->service_count; i++) {
        const rep4_service_t *entry = &core->services[i];
        if (entry->service == service && entry->major == major) {
            return entry;
        }
    }
    return NULL;
}

static const rep4_service_decl_t *find_declaration(const roundie_elf_manifest_t *manifest, uint32_t service)
{
    for (uint32_t i = 0; i < manifest->count; i++) {
        if (manifest->services[i].service == service) {
            return &manifest->services[i];
        }
    }
    return NULL;
}

static bool permitted(const rep4_service_t *entry, const roundie_elf_manifest_t *manifest)
{
    return (entry->permission & ~manifest->permissions) == 0;
}

static rep4_timer_t *timer_of(rep4_core_t *core, rep_handle_t handle)
{
    for (uint32_t i = 0; i < REP4_TIMER_SLOTS; i++) {
        if (core->timers[i].open && core->timers[i].handle == handle) {
            return &core->timers[i];
        }
    }
    return NULL;
}

static void post_tick(rep4_core_t *core, rep4_timer_t *timer, uint32_t expirations, uint32_t flags,
                      int64_t now_us)
{
    timer->pending += expirations;
    rep_core_timer_event_t payload = {timer->pending, 0};
    rep_event_v4_t event;
    memset(&event, 0, sizeof(event));
    event.service = REP_SVC_CORE;
    event.kind = REP_CORE_EVENT_TIMER;
    event.flags = flags;
    event.handle = timer->handle;
    event.payload_length = sizeof(payload);
    event.monotonic_us = (uint64_t)now_us;
    memcpy(event.data, &payload, sizeof(payload));
    (void)rep4_events_post_state(&core->events, timer->record, &event);
}

/* Releases a timer whose handle the table has just closed. */
static void free_timer(rep4_core_t *core, rep4_timer_t *timer)
{
    rep4_events_release(&core->events, timer->record);
    memset(timer, 0, sizeof(*timer));
}

void rep4_core_init(rep4_core_t *core, const rep4_service_t *services, uint32_t service_count,
                    const uint32_t seeds[REP4_HANDLE_SLOTS], const rep_limits_t *limits)
{
    memset(core, 0, sizeof(*core));
    core->services = services;
    core->service_count = service_count;
    core->limits = *limits;
    core->limits.struct_size = sizeof(core->limits);
    core->limits.event_queue_capacity = REP4_EVENT_STREAM_CAPACITY;
    core->limits.max_operations = REP4_EVENT_RECORDS;
    core->limits.max_handles = REP4_HANDLE_SLOTS;
    if (core->limits.timer_quota == 0 || core->limits.timer_quota > REP4_TIMER_SLOTS) {
        core->limits.timer_quota = REP4_TIMER_SLOTS;
    }
    if (core->limits.timer_min_period_us == 0) {
        core->limits.timer_min_period_us = 1;
    }
    memset(core->limits.reserved, 0, sizeof(core->limits.reserved));
    rep4_handles_init(&core->handles, seeds);
    rep4_events_init(&core->events);
}

int32_t rep4_core_check_manifest(const rep4_core_t *core, const roundie_elf_manifest_t *manifest,
                                 uint32_t *service)
{
    for (uint32_t i = 0; i < manifest->count; i++) {
        const rep4_service_decl_t *declaration = &manifest->services[i];
        if ((declaration->flags & REP4_DECL_REQUIRED) == 0) {
            continue;
        }
        *service = declaration->service;
        const rep4_service_t *entry = find_service(core, declaration->service, declaration->major);
        if (entry == NULL || entry->minor < declaration->min_minor ||
            (declaration->features[0] & ~entry->features[0]) != 0 ||
            (declaration->features[1] & ~entry->features[1]) != 0) {
            return REP_ERR_UNSUPPORTED;
        }
        if (!permitted(entry, manifest)) {
            return REP_ERR_DENIED;
        }
    }
    *service = 0;
    return REP_OK;
}

void rep4_core_begin(rep4_core_t *core, uint32_t instance, const roundie_elf_manifest_t *manifest)
{
    rep4_events_reset(&core->events);
    memset(core->timers, 0, sizeof(core->timers));
    core->instance = instance;
    core->manifest = *manifest;
    core->phase = REP4_PHASE_ACTIVE;
}

void rep4_core_service_info(const rep4_core_t *core, uint32_t service, rep_service_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->service = service;
    out->state = REP_SVC_ABSENT;
    const rep4_service_t *newest = NULL;
    for (uint32_t i = 0; i < core->service_count; i++) {
        const rep4_service_t *entry = &core->services[i];
        if (entry->service != service) {
            continue;
        }
        if (out->major_min == 0 || entry->major < out->major_min) {
            out->major_min = entry->major;
        }
        if (newest == NULL || entry->major > newest->major) {
            newest = entry;
        }
    }
    const rep4_service_decl_t *declaration = find_declaration(&core->manifest, service);
    if (newest == NULL) {
        out->permission = declaration == NULL ? REP_PERM_NOT_DECLARED : REP_PERM_NOT_REQUIRED;
        return;
    }
    out->state = newest->state;
    out->reason = newest->state == REP_SVC_UNAVAILABLE ? newest->reason : 0;
    out->major_max = newest->major;
    out->minor_of_max = newest->minor;
    out->features[0] = newest->features[0];
    out->features[1] = newest->features[1];
    if (declaration == NULL) {
        out->permission = REP_PERM_NOT_DECLARED;
    } else if (newest->permission == 0) {
        out->permission = REP_PERM_NOT_REQUIRED;
    } else {
        /* Install-time grant: the manifest's permissions were accepted. */
        out->permission = permitted(newest, &core->manifest) ? REP_PERM_GRANTED : REP_PERM_NOT_DECLARED;
    }
}

void rep4_core_limits(const rep4_core_t *core, rep_limits_t *out)
{
    *out = core->limits;
}

int32_t rep4_core_service_get(const rep4_core_t *core, uint32_t service, uint32_t major,
                              uint32_t min_minor, const void **table)
{
    *table = NULL;
    const rep4_service_t *entry = find_service(core, service, major);
    if (entry == NULL || entry->minor < min_minor || entry->table == NULL) {
        return REP_ERR_UNSUPPORTED;
    }
    const rep4_service_decl_t *declaration = find_declaration(&core->manifest, service);
    if (declaration == NULL || declaration->major != major || !permitted(entry, &core->manifest)) {
        return REP_ERR_DENIED;
    }
    if (entry->state != REP_SVC_PRESENT) {
        return REP_ERR_UNAVAILABLE;
    }
    *table = entry->table;
    return REP_OK;
}

int32_t rep4_core_timer_start(rep4_core_t *core, int64_t now_us, uint32_t period_us, uint32_t flags,
                              rep_handle_t *out)
{
    *out = 0;
    if (core->phase == REP4_PHASE_STOPPING || core->phase == REP4_PHASE_IDLE) {
        return REP_ERR_STOPPING;
    }
    if ((flags & ~REP_TIMER_F_ONE_SHOT) != 0 || period_us < core->limits.timer_min_period_us) {
        return REP_ERR_INVALID;
    }
    uint32_t index = core->limits.timer_quota;
    for (uint32_t i = 0; i < core->limits.timer_quota; i++) {
        if (!core->timers[i].open) {
            index = i;
            break;
        }
    }
    if (index == core->limits.timer_quota) {
        return REP_ERR_LIMIT;
    }
    uint32_t record = 0;
    if (rep4_events_reserve(&core->events, REP4_RECORD_STATE, &record) != REP_OK) {
        return REP_ERR_LIMIT;
    }
    rep_handle_t handle = 0;
    if (rep4_handles_open(&core->handles, core->instance, REP4_HANDLE_TYPE_TIMER, REP_SVC_CORE, index,
                          &handle) != REP_OK) {
        rep4_events_release(&core->events, record);
        return REP_ERR_LIMIT;
    }
    rep4_timer_t *timer = &core->timers[index];
    timer->open = true;
    timer->running = true;
    timer->one_shot = (flags & REP_TIMER_F_ONE_SHOT) != 0;
    timer->handle = handle;
    timer->record = record;
    timer->period_us = period_us;
    timer->pending = 0;
    timer->due_us = now_us + (int64_t)period_us;
    *out = handle;
    return REP_OK;
}

int32_t rep4_core_timer_set(rep4_core_t *core, int64_t now_us, rep_handle_t handle, uint32_t period_us,
                            uint32_t flags)
{
    if (core->phase == REP4_PHASE_STOPPING || core->phase == REP4_PHASE_IDLE) {
        return REP_ERR_STOPPING;
    }
    rep4_timer_t *timer = handle == 0 ? NULL : timer_of(core, handle);
    if (timer == NULL) {
        return REP_ERR_STALE;
    }
    if ((flags & ~REP_TIMER_F_ONE_SHOT) != 0 ||
        (period_us != 0 && period_us < core->limits.timer_min_period_us)) {
        return REP_ERR_INVALID;
    }
    /* A fresh record drops an undelivered tick of the previous arming. */
    rep4_events_release(&core->events, timer->record);
    if (rep4_events_reserve(&core->events, REP4_RECORD_STATE, &timer->record) != REP_OK) {
        return REP_ERR_LIMIT; /* cannot happen: the record just released is free */
    }
    timer->running = period_us != 0;
    timer->one_shot = (flags & REP_TIMER_F_ONE_SHOT) != 0;
    timer->period_us = period_us;
    timer->pending = 0;
    timer->due_us = now_us + (int64_t)period_us;
    return REP_OK;
}

int32_t rep4_core_handle_close(rep4_core_t *core, rep_handle_t handle)
{
    rep4_timer_t *timer = timer_of(core, handle);
    uint32_t resource = 0;
    bool was_live = false;
    int32_t result = rep4_handles_close(&core->handles, core->instance, handle, REP_OK, &resource, &was_live);
    if (result == REP_OK && was_live) {
        rep4_events_purge_handle(&core->events, handle);
        if (timer != NULL) {
            free_timer(core, timer);
        }
    }
    return result;
}

int32_t rep4_core_handle_status(const rep4_core_t *core, rep_handle_t handle, rep_handle_status_t *out)
{
    return rep4_handles_status(&core->handles, core->instance, handle, out);
}

void rep4_core_tick(rep4_core_t *core, int64_t now_us)
{
    if (core->phase != REP4_PHASE_ACTIVE) {
        return;
    }
    for (uint32_t i = 0; i < REP4_TIMER_SLOTS; i++) {
        rep4_timer_t *timer = &core->timers[i];
        if (!timer->open || !timer->running || now_us < timer->due_us) {
            continue;
        }
        if (timer->one_shot) {
            timer->running = false;
            post_tick(core, timer, 1, 0, now_us);
            continue;
        }
        /* A late executor counts every period that passed, never bursts. */
        uint64_t late = (uint64_t)(now_us - timer->due_us);
        uint64_t expirations = 1U + late / timer->period_us;
        timer->due_us += (int64_t)(expirations * timer->period_us);
        if (expirations > UINT32_MAX - timer->pending) {
            expirations = UINT32_MAX - timer->pending;
        }
        post_tick(core, timer, (uint32_t)expirations, 0, now_us);
    }
}

bool rep4_core_next(rep4_core_t *core, rep_event_v4_t *out)
{
    if (core->phase != REP4_PHASE_ACTIVE || !rep4_events_next(&core->events, out)) {
        return false;
    }
    if (out->service == REP_SVC_CORE && out->kind == REP_CORE_EVENT_TIMER) {
        rep4_timer_t *timer = timer_of(core, out->handle);
        if (timer != NULL) {
            timer->pending = 0;
        }
    }
    return true;
}

void rep4_core_suspend(rep4_core_t *core)
{
    if (core->phase != REP4_PHASE_ACTIVE) {
        return;
    }
    core->phase = REP4_PHASE_SUSPENDED;
    rep4_events_suspend(&core->events);
}

void rep4_core_resume(rep4_core_t *core, int64_t now_us)
{
    if (core->phase != REP4_PHASE_SUSPENDED) {
        return;
    }
    core->phase = REP4_PHASE_ACTIVE;
    rep4_events_resume(&core->events);
    for (uint32_t i = 0; i < REP4_TIMER_SLOTS; i++) {
        rep4_timer_t *timer = &core->timers[i];
        if (!timer->open || !timer->running) {
            continue;
        }
        if (!timer->one_shot) {
            timer->due_us = now_us + (int64_t)timer->period_us;
        } else if (now_us >= timer->due_us) {
            timer->running = false;
            post_tick(core, timer, 1, REP_EVENT_F_GAP, now_us);
        }
    }
}

uint32_t rep4_core_stop(rep4_core_t *core)
{
    if (core->phase == REP4_PHASE_IDLE) {
        return 0;
    }
    core->phase = REP4_PHASE_STOPPING;
    uint32_t closed = 0;
    rep_handle_t handle = 0;
    while (rep4_handles_next_owned(&core->handles, core->instance, &handle)) {
        uint32_t resource = 0;
        bool was_live = false;
        if (rep4_handles_close(&core->handles, core->instance, handle, REP_ERR_STOPPING, &resource,
                               &was_live) != REP_OK || !was_live) {
            break; /* cannot happen for a handle next_owned returned */
        }
        closed++;
    }
    memset(core->timers, 0, sizeof(core->timers));
    rep4_events_reset(&core->events);
    return closed;
}

void rep4_core_end(rep4_core_t *core)
{
    rep4_core_stop(core);
    rep4_events_reset(&core->events);
    memset(core->timers, 0, sizeof(core->timers));
    memset(&core->manifest, 0, sizeof(core->manifest));
    core->instance = 0;
    core->phase = REP4_PHASE_IDLE;
}
