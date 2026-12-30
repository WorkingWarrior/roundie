#include "rep4_core.h"
#include <stddef.h>
#include <string.h>

static const rep4_service_t *find_in(const rep4_service_t *services, uint32_t service_count, uint32_t service,
                                     uint32_t major)
{
    for (uint32_t i = 0; i < service_count; i++) {
        const rep4_service_t *entry = &services[i];
        if (entry->service == service && entry->major == major) {
            return entry;
        }
    }
    return NULL;
}

static const rep4_service_t *find_service(const rep4_core_t *core, uint32_t service, uint32_t major)
{
    return find_in(core->services, core->service_count, service, major);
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

/* True when the firmware's `entry` meets the declaration (rep4.h): major_min
 * at min_minor with the required features, or any newer major of the range. */
static bool meets(const rep4_service_t *entry, const rep4_service_decl_t *declaration)
{
    if (entry->major < declaration->major_min || entry->major > declaration->major_max) {
        return false;
    }
    if (entry->major > declaration->major_min) {
        return true;
    }
    return entry->minor >= declaration->min_minor &&
        (declaration->features[0] & ~entry->features[0]) == 0 &&
        (declaration->features[1] & ~entry->features[1]) == 0;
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

static rep4_op_t *op_by_token(rep4_core_t *core, uint32_t token)
{
    if (token == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        if (core->ops[i].state != REP4_OP_FREE && core->ops[i].token == token) {
            return &core->ops[i];
        }
    }
    return NULL;
}

static rep4_op_t *op_by_handle(rep4_core_t *core, rep_handle_t handle)
{
    if (handle == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        if (core->ops[i].state != REP4_OP_FREE && core->ops[i].handle == handle) {
            return &core->ops[i];
        }
    }
    return NULL;
}

static bool op_unfinished(const rep4_op_t *op)
{
    return op->state == REP4_OP_PENDING || op->state == REP4_OP_RUNNING ||
        op->state == REP4_OP_CANCEL_REQUESTED;
}

/* The operation's handle is gone (closed by the application or at stop): an
 * unfinished operation is DETACHED, a finished one is freed. The TERMINAL
 * record is released either way; nothing will be delivered. */
static void op_drop_handle(rep4_core_t *core, rep4_op_t *op)
{
    if (op->state != REP4_OP_RETIRED) {
        rep4_events_release(&core->events, op->record);
    }
    if (op_unfinished(op)) {
        op->cancelled = op->state == REP4_OP_CANCEL_REQUESTED;
        op->begun = op->state != REP4_OP_PENDING;
        op->state = REP4_OP_DETACHED;
        op->handle = 0;
        op->record = 0;
        return;
    }
    /* Callers take the list after every close and stop, so it cannot fill. */
    if (core->released_count < REP4_OP_SLOTS) {
        core->released[core->released_count].service = op->service;
        core->released[core->released_count].token = op->token;
        core->released_count++;
    }
    memset(op, 0, sizeof(*op));
}

/* Releases a timer whose handle the table has just closed. */
static rep4_sub_t *sub_of(rep4_core_t *core, rep_handle_t handle)
{
    for (uint32_t i = 0; i < REP4_SUB_SLOTS; i++) {
        if (core->subs[i].open && core->subs[i].handle == handle) {
            return &core->subs[i];
        }
    }
    return NULL;
}

/* Admission refused at a quota or a full table. The caller learns it from the
 * result; the total tells diagnostics apart from a lost event. */
static int32_t refused(rep4_core_t *core)
{
    core->admission_refused++;
    return REP_ERR_LIMIT;
}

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
    core->limits.event_queue_capacity = 0; /* no stream FIFO (X1) */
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
    return rep4_check_services(core->services, core->service_count, manifest, service);
}

int32_t rep4_check_services(const rep4_service_t *services, uint32_t service_count,
                            const roundie_elf_manifest_t *manifest, uint32_t *service)
{
    for (uint32_t i = 0; i < manifest->count; i++) {
        const rep4_service_decl_t *declaration = &manifest->services[i];
        if ((declaration->flags & REP4_DECL_REQUIRED) == 0) {
            continue;
        }
        *service = declaration->service;
        /* Any offered major of the range will do; permission is checked on
         * the ones that meet the declaration. */
        bool supported = false;
        bool allowed = false;
        for (uint32_t j = 0; j < service_count; j++) {
            const rep4_service_t *entry = &services[j];
            if (entry->service != declaration->service || !meets(entry, declaration)) {
                continue;
            }
            supported = true;
            if (permitted(entry, manifest)) {
                allowed = true;
            }
        }
        if (!supported) {
            return REP_ERR_UNSUPPORTED;
        }
        if (!allowed) {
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
    memset(core->subs, 0, sizeof(core->subs));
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
    if (declaration == NULL || major < declaration->major_min || major > declaration->major_max ||
        !permitted(entry, &core->manifest)) {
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
        return refused(core);
    }
    uint32_t record = 0;
    if (rep4_events_reserve(&core->events, REP4_RECORD_STATE, &record) != REP_OK) {
        return refused(core);
    }
    rep_handle_t handle = 0;
    if (rep4_handles_open(&core->handles, core->instance, REP4_HANDLE_TYPE_TIMER, REP_SVC_CORE, index,
                          &handle) != REP_OK) {
        rep4_events_release(&core->events, record);
        return refused(core);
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

int32_t rep4_core_sub_open(rep4_core_t *core, uint16_t service, uint16_t topic, rep_handle_t *out)
{
    *out = 0;
    if (core->phase == REP4_PHASE_STOPPING || core->phase == REP4_PHASE_IDLE) {
        return REP_ERR_STOPPING;
    }
    uint32_t index = REP4_SUB_SLOTS;
    for (uint32_t i = 0; i < REP4_SUB_SLOTS; i++) {
        if (!core->subs[i].open) {
            index = i;
            break;
        }
    }
    if (index == REP4_SUB_SLOTS) {
        return refused(core);
    }
    uint32_t record = 0;
    if (rep4_events_reserve(&core->events, REP4_RECORD_STATE, &record) != REP_OK) {
        return refused(core);
    }
    rep_handle_t handle = 0;
    if (rep4_handles_open(&core->handles, core->instance, REP4_HANDLE_TYPE_SUBSCRIPTION, service, index,
                          &handle) != REP_OK) {
        rep4_events_release(&core->events, record);
        return refused(core);
    }
    rep4_sub_t *sub = &core->subs[index];
    sub->open = true;
    sub->service = service;
    sub->topic = topic;
    sub->handle = handle;
    sub->record = record;
    *out = handle;
    return REP_OK;
}

uint32_t rep4_core_sub_post(rep4_core_t *core, uint16_t service, uint16_t topic, const rep_event_v4_t *event)
{
    if (core->phase != REP4_PHASE_ACTIVE && core->phase != REP4_PHASE_SUSPENDED) {
        return 0;
    }
    uint32_t posted = 0;
    for (uint32_t i = 0; i < REP4_SUB_SLOTS; i++) {
        rep4_sub_t *sub = &core->subs[i];
        if (!sub->open || sub->service != service || sub->topic != topic) {
            continue;
        }
        rep_event_v4_t copy = *event;
        copy.service = service;
        copy.handle = sub->handle;
        if (rep4_events_post_state(&core->events, sub->record, &copy) == REP_OK) {
            posted++;
        }
    }
    return posted;
}

int32_t rep4_core_sub_post_handle(rep4_core_t *core, rep_handle_t handle, const rep_event_v4_t *event)
{
    rep4_sub_t *sub = handle == 0 ? NULL : sub_of(core, handle);
    if (sub == NULL || (core->phase != REP4_PHASE_ACTIVE && core->phase != REP4_PHASE_SUSPENDED)) {
        return REP_ERR_STALE;
    }
    rep_event_v4_t copy = *event;
    copy.service = sub->service;
    copy.handle = sub->handle;
    return rep4_events_post_state(&core->events, sub->record, &copy);
}

uint32_t rep4_core_sub_count(const rep4_core_t *core, uint16_t service, uint16_t topic)
{
    uint32_t count = 0;
    if (core->phase == REP4_PHASE_IDLE) {
        return 0;
    }
    for (uint32_t i = 0; i < REP4_SUB_SLOTS; i++) {
        const rep4_sub_t *sub = &core->subs[i];
        if (sub->open && sub->service == service && sub->topic == topic) {
            count++;
        }
    }
    return count;
}

int32_t rep4_core_handle_close(rep4_core_t *core, rep_handle_t handle)
{
    rep4_timer_t *timer = timer_of(core, handle);
    rep4_op_t *op = op_by_handle(core, handle);
    rep4_sub_t *sub = sub_of(core, handle);
    uint32_t resource = 0;
    bool was_live = false;
    int32_t result = rep4_handles_close(&core->handles, core->instance, handle, REP_OK, &resource, &was_live);
    if (result == REP_OK && was_live) {
        if (timer != NULL) {
            free_timer(core, timer);
        }
        if (sub != NULL) {
            rep4_events_release(&core->events, sub->record);
            memset(sub, 0, sizeof(*sub));
        }
        if (op != NULL) {
            op_drop_handle(core, op);
        }
    }
    return result;
}

int32_t rep4_core_op_submit(rep4_core_t *core, uint16_t service, rep_handle_t *out, uint32_t *token)
{
    *out = 0;
    *token = 0;
    if (core->phase == REP4_PHASE_STOPPING || core->phase == REP4_PHASE_IDLE) {
        return REP_ERR_STOPPING;
    }
    rep4_op_t *op = NULL;
    uint32_t index = 0;
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        if (core->ops[i].state == REP4_OP_FREE) {
            op = &core->ops[i];
            index = i;
            break;
        }
    }
    if (op == NULL) {
        return refused(core);
    }
    uint32_t record = 0;
    if (rep4_events_reserve(&core->events, REP4_RECORD_TERMINAL, &record) != REP_OK) {
        return refused(core);
    }
    rep_handle_t handle = 0;
    if (rep4_handles_open(&core->handles, core->instance, REP4_HANDLE_TYPE_OPERATION, service, index,
                          &handle) != REP_OK) {
        rep4_events_release(&core->events, record);
        return refused(core);
    }
    core->op_serial++;
    if (core->op_serial == 0) {
        core->op_serial = 1; /* 2^32 operations per boot: tokens of freed slots only */
    }
    op->state = REP4_OP_PENDING;
    op->service = service;
    op->token = core->op_serial;
    op->instance = core->instance;
    op->handle = handle;
    op->record = record;
    *out = handle;
    *token = op->token;
    return REP_OK;
}

int32_t rep4_core_op_submit_detached(rep4_core_t *core, uint16_t service, uint32_t *token)
{
    *token = 0;
    if (core->phase != REP4_PHASE_STOPPING) {
        return REP_ERR_STOPPING;
    }
    rep4_op_t *op = NULL;
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        if (core->ops[i].state == REP4_OP_FREE) {
            op = &core->ops[i];
            break;
        }
    }
    if (op == NULL) {
        return refused(core);
    }
    core->op_serial++;
    if (core->op_serial == 0) {
        core->op_serial = 1;
    }
    memset(op, 0, sizeof(*op));
    op->state = REP4_OP_DETACHED;
    op->service = service;
    op->token = core->op_serial;
    op->instance = core->instance;
    *token = op->token;
    return REP_OK;
}

static rep4_op_t *live_op(rep4_core_t *core, uint16_t service, rep_handle_t handle)
{
    uint32_t resource = 0;
    if (rep4_handles_lookup(&core->handles, core->instance, handle, REP4_HANDLE_TYPE_OPERATION, &resource) !=
        REP_OK || resource >= REP4_OP_SLOTS) {
        return NULL;
    }
    rep4_op_t *op = &core->ops[resource];
    if (op->state == REP4_OP_FREE || op->handle != handle || op->service != service) {
        return NULL;
    }
    return op;
}

int32_t rep4_core_op_cancel(rep4_core_t *core, uint16_t service, rep_handle_t handle)
{
    rep4_op_t *op = live_op(core, service, handle);
    if (op == NULL) {
        return REP_ERR_STALE;
    }
    if (op->state == REP4_OP_PENDING || op->state == REP4_OP_RUNNING) {
        op->state = REP4_OP_CANCEL_REQUESTED;
    }
    return REP_OK;
}

int32_t rep4_core_op_find(const rep4_core_t *core, uint16_t service, rep_handle_t handle, uint32_t *token,
                          rep4_op_state_t *state)
{
    rep4_op_t *op = live_op((rep4_core_t *)core, service, handle);
    if (op == NULL) {
        return REP_ERR_STALE;
    }
    *token = op->token;
    *state = (rep4_op_state_t)op->state;
    return REP_OK;
}

int32_t rep4_core_op_begin(rep4_core_t *core, uint32_t token, bool *detached)
{
    *detached = false;
    rep4_op_t *op = op_by_token(core, token);
    if (op == NULL) {
        return REP_ERR_STALE;
    }
    if (op->state == REP4_OP_PENDING) {
        op->state = REP4_OP_RUNNING;
        return REP_OK;
    }
    if (op->state == REP4_OP_CANCEL_REQUESTED) {
        return REP_ERR_CANCELLED;
    }
    if (op->state == REP4_OP_DETACHED) {
        if (op->cancelled) {
            return REP_ERR_CANCELLED;
        }
        if (op->begun) {
            return REP_ERR_STALE;
        }
        op->begun = true;
        *detached = true;
        return REP_OK;
    }
    return REP_ERR_STALE; /* RUNNING already, or finished */
}

bool rep4_core_op_should_stop(const rep4_core_t *core, uint32_t token)
{
    const rep4_op_t *op = op_by_token((rep4_core_t *)core, token);
    return op == NULL || op->state == REP4_OP_CANCEL_REQUESTED ||
        (op->state == REP4_OP_DETACHED && op->cancelled);
}

int32_t rep4_core_op_finish(rep4_core_t *core, uint32_t token, int32_t status, uint32_t revision,
                            const void *payload, uint32_t length, int64_t now_us)
{
    if (length > REP_EVENT_DATA_SIZE || (length != 0 && payload == NULL)) {
        core->events.total_lost++; /* a service bug: this completion never arrives */
        return REP_ERR_INVALID;
    }
    rep4_op_t *op = op_by_token(core, token);
    if (op == NULL) {
        return REP_ERR_STALE;
    }
    if (op->state == REP4_OP_DETACHED) {
        memset(op, 0, sizeof(*op));
        return REP_ERR_STOPPING;
    }
    if (!op_unfinished(op)) {
        return REP_ERR_STALE;
    }
    rep_event_v4_t event;
    memset(&event, 0, sizeof(event));
    event.service = op->service;
    event.kind = REP_EVENT_COMPLETED;
    event.flags = REP_EVENT_F_TERMINAL;
    event.handle = op->handle;
    event.revision = revision;
    event.payload_length = length;
    event.monotonic_us = (uint64_t)now_us;
    event.status = status;
    if (length != 0) {
        memcpy(event.data, payload, length);
    }
    if (rep4_events_post_terminal(&core->events, op->record, &event) != REP_OK) {
        return REP_ERR_INVALID; /* cannot happen: the record is reserved and unposted */
    }
    op->state = REP4_OP_READY;
    return REP_OK;
}

rep4_op_state_t rep4_core_op_state(const rep4_core_t *core, uint32_t token)
{
    const rep4_op_t *op = op_by_token((rep4_core_t *)core, token);
    return op == NULL ? REP4_OP_FREE : (rep4_op_state_t)op->state;
}

uint32_t rep4_core_take_released(rep4_core_t *core, rep4_released_t *out, uint32_t capacity)
{
    uint32_t count = core->released_count < capacity ? core->released_count : capacity;
    memcpy(out, core->released, count * sizeof(*out));
    memmove(core->released, &core->released[count], (core->released_count - count) * sizeof(*out));
    core->released_count -= count;
    return count;
}

uint32_t rep4_core_op_count(const rep4_core_t *core)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        if (core->ops[i].state != REP4_OP_FREE) {
            count++;
        }
    }
    return count;
}

int32_t rep4_core_handle_status(const rep4_core_t *core, rep_handle_t handle, rep_handle_status_t *out)
{
    return rep4_handles_status(&core->handles, core->instance, handle, out);
}

uint32_t rep4_core_until_due(const rep4_core_t *core, int64_t now_us)
{
    uint32_t until = UINT32_MAX;
    if (core->phase != REP4_PHASE_ACTIVE) {
        return until;
    }
    for (uint32_t i = 0; i < REP4_TIMER_SLOTS; i++) {
        const rep4_timer_t *timer = &core->timers[i];
        if (!timer->open || !timer->running) {
            continue;
        }
        if (timer->due_us <= now_us) {
            return 0;
        }
        int64_t remaining = timer->due_us - now_us;
        if (remaining < (int64_t)until) {
            until = (uint32_t)remaining;
        }
    }
    return until;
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
    } else if (out->kind == REP_EVENT_COMPLETED) {
        rep4_op_t *op = op_by_handle(core, out->handle);
        if (op != NULL && op->state == REP4_OP_READY) {
            /* Delivered once: the record is free again; the results stay until close. */
            op->state = REP4_OP_RETIRED;
            rep4_events_release(&core->events, op->record);
            op->record = 0;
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

/* Everything the instance owned has been closed or detached by now: a record,
 * handle or operation still held was leaked. Checked before the tables are
 * wiped, which would otherwise hide it. */
static uint32_t still_owned(const rep4_core_t *core)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        count += core->events.records[i].state != REP4_RECORD_FREE ? 1U : 0U;
    }
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        const rep4_op_t *op = &core->ops[i];
        count += op->state != REP4_OP_FREE && op->state != REP4_OP_DETACHED && op->instance == core->instance ? 1U : 0U;
    }
    return count + rep4_handles_count(&core->handles, core->instance);
}

/* A timer or subscription slot still open although its handle is gone: close
 * frees the slot, so nothing would ever release its record. */
static uint32_t orphan_slots(const rep4_core_t *core)
{
    uint32_t count = 0;
    uint32_t resource = 0;
    for (uint32_t i = 0; i < REP4_TIMER_SLOTS; i++) {
        count += core->timers[i].open &&
            rep4_handles_lookup(&core->handles, core->instance, core->timers[i].handle, REP4_HANDLE_TYPE_TIMER,
                                &resource) != REP_OK ? 1U : 0U;
    }
    for (uint32_t i = 0; i < REP4_SUB_SLOTS; i++) {
        count += core->subs[i].open &&
            rep4_handles_lookup(&core->handles, core->instance, core->subs[i].handle, REP4_HANDLE_TYPE_SUBSCRIPTION,
                                &resource) != REP_OK ? 1U : 0U;
    }
    return count;
}

uint32_t rep4_core_stop(rep4_core_t *core)
{
    if (core->phase == REP4_PHASE_IDLE) {
        return 0;
    }
    core->phase = REP4_PHASE_STOPPING;
    for (uint32_t i = 0; i < REP4_OP_SLOTS; i++) {
        rep4_op_t *op = &core->ops[i];
        if (op->state != REP4_OP_FREE && op->state != REP4_OP_DETACHED && op->instance == core->instance) {
            op_drop_handle(core, op);
        }
    }
    core->leaked += orphan_slots(core);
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
    for (uint32_t i = 0; i < REP4_TIMER_SLOTS; i++) {
        if (core->timers[i].open) {
            rep4_events_release(&core->events, core->timers[i].record);
        }
    }
    for (uint32_t i = 0; i < REP4_SUB_SLOTS; i++) {
        if (core->subs[i].open) {
            rep4_events_release(&core->events, core->subs[i].record);
        }
    }
    core->leaked += still_owned(core);
    memset(core->timers, 0, sizeof(core->timers));
    memset(core->subs, 0, sizeof(core->subs));
    rep4_events_reset(&core->events);
    return closed;
}

void rep4_core_end(rep4_core_t *core)
{
    rep4_core_stop(core);
    rep4_events_reset(&core->events);
    memset(core->timers, 0, sizeof(core->timers));
    memset(core->subs, 0, sizeof(core->subs));
    memset(&core->manifest, 0, sizeof(core->manifest));
    core->instance = 0;
    core->phase = REP4_PHASE_IDLE;
}
