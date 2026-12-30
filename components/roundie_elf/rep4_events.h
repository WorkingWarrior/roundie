#pragma once
/* ABI 4 event dispatcher (docs/device-services.md sections 9.2-9.4). Pure
 * logic with no locking and no allocation: producers and the executor call it
 * under the manager's runtime lock.
 *
 * Classes, all in records reserved at admission:
 *   TERMINAL (terminal notice or completion): posted once, delivered once;
 *   STATE (timer tick, service state, input, levels): latest value,
 *   F_COALESCED when it replaced an undelivered update.
 * There is no stream FIFO (X1, user decision 2026-12-29: input MOVE stays a
 * coalescing state record; no service posted stream events).
 * Every post takes the next sequence number; next() delivers the pending item
 * with the lowest one, so delivery follows production order across classes.
 * A coalesced state record moves to the position of its newest update. */
#include <stdbool.h>
#include <stdint.h>
#include "rep/rep4.h"

#define REP4_EVENT_RECORDS 32U        /* limits.max_operations */
/* Section 9.3 liveness: a pending state record is delivered first once this
 * many other items were delivered while it waited, unless the previous
 * delivery was such a record: then sequence order applies, so aged records
 * cannot hold back other items (EXPERIMENTAL bound). */
#define REP4_EVENT_STATE_MAX_WAIT 8U

typedef enum {
    REP4_RECORD_TERMINAL = 1,
    REP4_RECORD_STATE = 2,
} rep4_record_class_t;

typedef enum {
    REP4_RECORD_FREE = 0,
    REP4_RECORD_IDLE,    /* reserved, nothing pending */
    REP4_RECORD_PENDING, /* posted, not delivered */
    REP4_RECORD_SPENT,   /* terminal delivered; stays reserved until released */
} rep4_record_state_t;

typedef struct {
    uint8_t state;        /* rep4_record_state_t */
    uint8_t record_class; /* rep4_record_class_t */
    bool posted;          /* TERMINAL: single shot */
    uint32_t sequence;
    uint32_t waiting_since; /* STATE: queue deliveries when it became pending */
    rep_event_v4_t event;
} rep4_event_record_t;

typedef struct {
    rep4_event_record_t records[REP4_EVENT_RECORDS];
    uint32_t next_sequence;
    uint32_t deliveries;      /* items delivered, wraps; for STATE_MAX_WAIT */
    bool aged_last;           /* the last delivery was an aged state record */
    bool suspended;
    /* Diagnostics, never reset by suspend. */
    uint32_t total_coalesced;
    /* A post that found no record to land in: the event is lost. Never expected. */
    uint32_t total_lost;
} rep4_event_queue_t;

void rep4_events_init(rep4_event_queue_t *queue);

/* Stop: forgets every record. Sequence numbers continue. */
void rep4_events_reset(rep4_event_queue_t *queue);

/* Admission: REP_OK with *index, or REP_ERR_LIMIT when every record is
 * reserved (the caller then refuses the operation and posts nothing). */
int32_t rep4_events_reserve(rep4_event_queue_t *queue, rep4_record_class_t record_class, uint32_t *index);

/* Frees a reservation and anything it still has pending. */
void rep4_events_release(rep4_event_queue_t *queue, uint32_t index);

/* REP_ERR_INVALID when the record is not a reserved STATE record or the
 * payload is longer than REP_EVENT_DATA_SIZE. */
int32_t rep4_events_post_state(rep4_event_queue_t *queue, uint32_t index, const rep_event_v4_t *event);

/* Adds F_GUARANTEED. REP_ERR_INVALID when the record is not a reserved TERMINAL record, was
 * already posted, or the payload is too long. */
int32_t rep4_events_post_terminal(rep4_event_queue_t *queue, uint32_t index, const rep_event_v4_t *event);

/* Delivery pauses; reserved records keep their pending updates. */
void rep4_events_suspend(rep4_event_queue_t *queue);

/* Delivery resumes; records pending across the pause carry F_GAP. */
void rep4_events_resume(rep4_event_queue_t *queue);

/* The pending item with the lowest sequence number, or false when nothing is
 * pending or delivery is suspended. */
bool rep4_events_next(rep4_event_queue_t *queue, rep_event_v4_t *out);

bool rep4_events_pending(const rep4_event_queue_t *queue);
