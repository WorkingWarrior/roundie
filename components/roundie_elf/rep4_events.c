#include "rep4_events.h"
#include <stddef.h>
#include <string.h>

/* Wrap-safe: valid while pending items are fewer than 2^31 posts apart. */
static bool earlier(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static uint32_t take_sequence(rep4_event_queue_t *queue)
{
    uint32_t sequence = queue->next_sequence;
    queue->next_sequence++;
    return sequence;
}

static bool valid_payload(const rep_event_v4_t *event)
{
    return event != NULL && event->payload_length <= REP_EVENT_DATA_SIZE;
}

static rep4_event_record_t *reserved(rep4_event_queue_t *queue, uint32_t index, rep4_record_class_t record_class)
{
    if (queue == NULL || index >= REP4_EVENT_RECORDS) {
        return NULL;
    }
    rep4_event_record_t *record = &queue->records[index];
    if (record->state == REP4_RECORD_FREE || record->record_class != record_class) {
        return NULL;
    }
    return record;
}

void rep4_events_init(rep4_event_queue_t *queue)
{
    memset(queue, 0, sizeof(*queue));
    queue->next_sequence = 1;
}

void rep4_events_reset(rep4_event_queue_t *queue)
{
    uint32_t sequence = queue->next_sequence;
    uint32_t total_dropped = queue->total_dropped;
    uint32_t total_coalesced = queue->total_coalesced;
    memset(queue, 0, sizeof(*queue));
    queue->next_sequence = sequence;
    queue->total_dropped = total_dropped;
    queue->total_coalesced = total_coalesced;
}

int32_t rep4_events_reserve(rep4_event_queue_t *queue, rep4_record_class_t record_class, uint32_t *index)
{
    if (queue == NULL || index == NULL ||
        (record_class != REP4_RECORD_TERMINAL && record_class != REP4_RECORD_STATE)) {
        return REP_ERR_INVALID;
    }
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        rep4_event_record_t *record = &queue->records[i];
        if (record->state == REP4_RECORD_FREE) {
            memset(record, 0, sizeof(*record));
            record->state = REP4_RECORD_IDLE;
            record->record_class = (uint8_t)record_class;
            *index = i;
            return REP_OK;
        }
    }
    return REP_ERR_LIMIT;
}

void rep4_events_release(rep4_event_queue_t *queue, uint32_t index)
{
    if (queue == NULL || index >= REP4_EVENT_RECORDS) {
        return;
    }
    memset(&queue->records[index], 0, sizeof(queue->records[index]));
}

int32_t rep4_events_post_state(rep4_event_queue_t *queue, uint32_t index, const rep_event_v4_t *event)
{
    rep4_event_record_t *record = reserved(queue, index, REP4_RECORD_STATE);
    if (record == NULL || !valid_payload(event)) {
        return REP_ERR_INVALID;
    }
    bool coalesced = record->state == REP4_RECORD_PENDING;
    uint32_t held_flags = coalesced ? record->event.flags & REP_EVENT_F_GAP : 0;
    record->event = *event;
    record->event.flags |= held_flags;
    if (coalesced) {
        record->event.flags |= REP_EVENT_F_COALESCED;
        queue->total_coalesced++;
    } else {
        record->waiting_since = queue->deliveries;
    }
    record->sequence = take_sequence(queue);
    record->state = REP4_RECORD_PENDING;
    return REP_OK;
}

int32_t rep4_events_post_terminal(rep4_event_queue_t *queue, uint32_t index, const rep_event_v4_t *event)
{
    rep4_event_record_t *record = reserved(queue, index, REP4_RECORD_TERMINAL);
    if (record == NULL || record->posted || !valid_payload(event)) {
        return REP_ERR_INVALID;
    }
    record->event = *event;
    record->event.flags |= REP_EVENT_F_GUARANTEED;
    record->sequence = take_sequence(queue);
    record->state = REP4_RECORD_PENDING;
    record->posted = true;
    if ((event->flags & REP_EVENT_F_TERMINAL) != 0 && event->handle != 0) {
        rep4_events_purge_handle(queue, event->handle);
    }
    return REP_OK;
}

int32_t rep4_events_post_stream(rep4_event_queue_t *queue, const rep_event_v4_t *event)
{
    if (queue == NULL || !valid_payload(event)) {
        return REP_ERR_INVALID;
    }
    uint32_t sequence = take_sequence(queue);
    if (queue->suspended) {
        queue->dropped++;
        queue->total_dropped++;
        return REP_OK;
    }
    if (queue->stream_count == REP4_EVENT_STREAM_CAPACITY) {
        queue->stream_head = (queue->stream_head + 1U) % REP4_EVENT_STREAM_CAPACITY;
        queue->stream_count--;
        queue->dropped++;
        queue->total_dropped++;
    }
    uint32_t tail = (queue->stream_head + queue->stream_count) % REP4_EVENT_STREAM_CAPACITY;
    queue->stream[tail].sequence = sequence;
    queue->stream[tail].event = *event;
    queue->stream_count++;
    return REP_OK;
}

void rep4_events_purge_handle(rep4_event_queue_t *queue, rep_handle_t handle)
{
    if (queue == NULL || handle == 0) {
        return;
    }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < queue->stream_count; i++) {
        rep4_stream_entry_t entry = queue->stream[(queue->stream_head + i) % REP4_EVENT_STREAM_CAPACITY];
        if (entry.event.handle == handle) {
            continue;
        }
        queue->stream[(queue->stream_head + kept) % REP4_EVENT_STREAM_CAPACITY] = entry;
        kept++;
    }
    queue->stream_count = kept;
}

void rep4_events_suspend(rep4_event_queue_t *queue)
{
    queue->dropped += queue->stream_count;
    queue->total_dropped += queue->stream_count;
    queue->stream_count = 0;
    queue->stream_head = 0;
    queue->suspended = true;
}

void rep4_events_resume(rep4_event_queue_t *queue)
{
    if (!queue->suspended) {
        return;
    }
    queue->suspended = false;
    queue->stream_gap = true;
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        if (queue->records[i].state == REP4_RECORD_PENDING) {
            queue->records[i].event.flags |= REP_EVENT_F_GAP;
        }
    }
}

bool rep4_events_next(rep4_event_queue_t *queue, rep_event_v4_t *out)
{
    if (queue == NULL || out == NULL || queue->suspended) {
        return false;
    }
    rep4_event_record_t *record = NULL;
    rep4_event_record_t *aged = NULL;
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        rep4_event_record_t *candidate = &queue->records[i];
        if (candidate->state != REP4_RECORD_PENDING) {
            continue;
        }
        if (record == NULL || earlier(candidate->sequence, record->sequence)) {
            record = candidate;
        }
        /* Section 9.3: a state record that keeps coalescing keeps moving to
         * the back; under a steady overload it would never be delivered. */
        uint32_t waited = queue->deliveries - candidate->waiting_since;
        if (!queue->aged_last && candidate->record_class == REP4_RECORD_STATE &&
            waited >= REP4_EVENT_STATE_MAX_WAIT &&
            (aged == NULL || waited > queue->deliveries - aged->waiting_since)) {
            aged = candidate;
        }
    }
    if (aged != NULL) {
        record = aged;
    }
    queue->aged_last = aged != NULL;
    bool stream = queue->stream_count > 0 && aged == NULL &&
        (record == NULL || earlier(queue->stream[queue->stream_head].sequence, record->sequence));
    if (stream) {
        *out = queue->stream[queue->stream_head].event;
        queue->stream_head = (queue->stream_head + 1U) % REP4_EVENT_STREAM_CAPACITY;
        queue->stream_count--;
        if (queue->dropped > 0) {
            out->flags |= REP_EVENT_F_DROPPED;
            out->dropped = queue->dropped;
            queue->dropped = 0;
        }
        if (queue->stream_gap) {
            out->flags |= REP_EVENT_F_GAP;
            queue->stream_gap = false;
        }
        queue->deliveries++;
        return true;
    }
    if (record == NULL) {
        return false;
    }
    *out = record->event;
    record->state = record->record_class == REP4_RECORD_TERMINAL ? REP4_RECORD_SPENT : REP4_RECORD_IDLE;
    queue->deliveries++;
    return true;
}

bool rep4_events_pending(const rep4_event_queue_t *queue)
{
    if (queue == NULL || queue->suspended) {
        return false;
    }
    if (queue->stream_count > 0) {
        return true;
    }
    for (uint32_t i = 0; i < REP4_EVENT_RECORDS; i++) {
        if (queue->records[i].state == REP4_RECORD_PENDING) {
            return true;
        }
    }
    return false;
}
