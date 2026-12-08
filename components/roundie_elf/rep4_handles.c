#include "rep4_handles.h"
#include <stddef.h>
#include <string.h>

#define TYPE_SHIFT 28U
#define SLOT_SHIFT REP4_HANDLE_GENERATION_BITS
#define SLOT_MASK UINT32_C(0xFF)

static rep_handle_t encode(uint32_t type, uint32_t slot, uint32_t generation)
{
    return (type << TYPE_SHIFT) | (slot << SLOT_SHIFT) | (generation & REP4_HANDLE_GENERATION_MASK);
}

static bool live(const rep4_handle_slot_t *slot)
{
    return slot->state == REP4_SLOT_OPEN || slot->state == REP4_SLOT_REVOKED ||
        slot->state == REP4_SLOT_EXPIRED;
}

static uint32_t slot_of(rep_handle_t handle)
{
    return (handle >> SLOT_SHIFT) & SLOT_MASK;
}

/* Index of the live slot `handle` names for `owner`, or -1. */
static int32_t live_index(const rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle)
{
    uint32_t index = slot_of(handle);
    if (table == NULL || owner == 0 || handle == 0 || index >= REP4_HANDLE_SLOTS) {
        return -1;
    }
    const rep4_handle_slot_t *slot = &table->slots[index];
    if (!live(slot) || slot->owner != owner || slot->type != (handle >> TYPE_SHIFT) ||
        slot->generation != (handle & REP4_HANDLE_GENERATION_MASK)) {
        return -1;
    }
    return (int32_t)index;
}

static const rep4_handle_slot_t *tombstone_slot(const rep4_handle_table_t *table, uint32_t owner,
                                                rep_handle_t handle)
{
    uint32_t index = slot_of(handle);
    if (table == NULL || owner == 0 || handle == 0 || index >= REP4_HANDLE_SLOTS) {
        return NULL;
    }
    const rep4_handle_slot_t *slot = &table->slots[index];
    if (!slot->tombstone || slot->tombstone_owner != owner ||
        slot->tombstone_type != (handle >> TYPE_SHIFT) ||
        slot->tombstone_generation != (handle & REP4_HANDLE_GENERATION_MASK)) {
        return NULL;
    }
    return slot;
}

void rep4_handles_init(rep4_handle_table_t *table, const uint32_t seeds[REP4_HANDLE_SLOTS])
{
    memset(table, 0, sizeof(*table));
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        table->slots[i].generation = seeds[i] & REP4_HANDLE_GENERATION_MASK;
        table->slots[i].boot_generation = table->slots[i].generation;
        table->slots[i].state = REP4_SLOT_FREE;
    }
}

int32_t rep4_handles_open(rep4_handle_table_t *table, uint32_t owner, rep4_handle_type_t type,
                          uint16_t service, uint32_t resource, rep_handle_t *out)
{
    if (table == NULL || out == NULL || owner == 0 || type < REP4_HANDLE_TYPE_TIMER ||
        type > REP4_HANDLE_TYPE_MAX) {
        return REP_ERR_INVALID;
    }
    /* Least recently freed first, so a tombstone lives as long as possible. */
    rep4_handle_slot_t *chosen = NULL;
    uint32_t chosen_index = 0;
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        rep4_handle_slot_t *slot = &table->slots[i];
        if (slot->state != REP4_SLOT_FREE) {
            continue;
        }
        if (chosen == NULL || slot->freed_at < chosen->freed_at) {
            chosen = slot;
            chosen_index = i;
        }
    }
    if (chosen == NULL) {
        return REP_ERR_LIMIT;
    }
    chosen->state = REP4_SLOT_OPEN;
    chosen->owner = owner;
    chosen->resource = resource;
    chosen->service = service;
    chosen->type = (uint8_t)type;
    chosen->final_status = REP_OK;
    chosen->tombstone = false;
    *out = encode((uint32_t)type, chosen_index, chosen->generation);
    return REP_OK;
}

int32_t rep4_handles_lookup(const rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                            rep4_handle_type_t type, uint32_t *resource)
{
    int32_t index = live_index(table, owner, handle);
    if (index < 0 || table->slots[index].type != (uint8_t)type) {
        return REP_ERR_STALE;
    }
    const rep4_handle_slot_t *slot = &table->slots[index];
    if (slot->state != REP4_SLOT_OPEN) {
        return REP_ERR_UNAVAILABLE;
    }
    if (resource != NULL) {
        *resource = slot->resource;
    }
    return REP_OK;
}

int32_t rep4_handles_revoke(rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                            bool expired, int32_t reason)
{
    int32_t index = live_index(table, owner, handle);
    if (index < 0 || table->slots[index].state != REP4_SLOT_OPEN) {
        return REP_ERR_STALE;
    }
    rep4_handle_slot_t *slot = &table->slots[index];
    slot->state = expired ? REP4_SLOT_EXPIRED : REP4_SLOT_REVOKED;
    slot->final_status = reason;
    return REP_OK;
}

int32_t rep4_handles_close(rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                           int32_t final_status, uint32_t *resource, bool *was_live)
{
    if (was_live == NULL) {
        return REP_ERR_INVALID;
    }
    *was_live = false;
    int32_t index = live_index(table, owner, handle);
    if (index < 0) {
        return tombstone_slot(table, owner, handle) != NULL ? REP_OK : REP_ERR_STALE;
    }
    rep4_handle_slot_t *slot = &table->slots[index];
    if (resource != NULL) {
        *resource = slot->resource;
    }
    slot->tombstone = true;
    slot->tombstone_type = slot->type;
    slot->tombstone_service = slot->service;
    slot->tombstone_generation = slot->generation;
    slot->tombstone_owner = slot->owner;
    slot->tombstone_status = slot->state == REP4_SLOT_OPEN ? final_status : slot->final_status;
    uint32_t next = (slot->generation + 1U) & REP4_HANDLE_GENERATION_MASK;
    slot->generation = next;
    slot->owner = 0;
    slot->resource = 0;
    slot->final_status = REP_OK;
    table->clock++;
    slot->freed_at = table->clock;
    /* Every generation of this slot has been used once since boot. */
    slot->state = next == slot->boot_generation ? REP4_SLOT_RETIRED : REP4_SLOT_FREE;
    *was_live = true;
    return REP_OK;
}

int32_t rep4_handles_status(const rep4_handle_table_t *table, uint32_t owner, rep_handle_t handle,
                            rep_handle_status_t *out)
{
    if (out == NULL) {
        return REP_ERR_INVALID;
    }
    int32_t index = live_index(table, owner, handle);
    rep_handle_status_t status;
    memset(&status, 0, sizeof(status));
    status.struct_size = sizeof(status);
    if (index >= 0) {
        const rep4_handle_slot_t *slot = &table->slots[index];
        status.service = slot->service;
        status.final_status = slot->final_status;
        if (slot->state == REP4_SLOT_OPEN) {
            status.state = REP_HANDLE_OPEN;
        } else if (slot->state == REP4_SLOT_REVOKED) {
            status.state = REP_HANDLE_REVOKED;
        } else {
            status.state = REP_HANDLE_EXPIRED;
        }
        *out = status;
        return REP_OK;
    }
    const rep4_handle_slot_t *slot = tombstone_slot(table, owner, handle);
    if (slot == NULL) {
        return REP_ERR_STALE;
    }
    status.service = slot->tombstone_service;
    status.state = REP_HANDLE_CLOSED;
    status.final_status = slot->tombstone_status;
    *out = status;
    return REP_OK;
}

bool rep4_handles_next_owned(const rep4_handle_table_t *table, uint32_t owner, rep_handle_t *out)
{
    if (table == NULL || out == NULL || owner == 0) {
        return false;
    }
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        const rep4_handle_slot_t *slot = &table->slots[i];
        if (live(slot) && slot->owner == owner) {
            *out = encode(slot->type, i, slot->generation);
            return true;
        }
    }
    return false;
}

uint32_t rep4_handles_count(const rep4_handle_table_t *table, uint32_t owner)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < REP4_HANDLE_SLOTS; i++) {
        if (live(&table->slots[i]) && table->slots[i].owner == owner) {
            count++;
        }
    }
    return count;
}
