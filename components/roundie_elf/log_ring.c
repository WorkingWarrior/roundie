/* Application log ring; see log_ring.h. */
#include <string.h>
#include "log_ring.h"

void log_ring_init(log_ring_t *ring)
{
    memset(ring->lines, 0, sizeof(ring->lines));
    atomic_store(&ring->head, 0);
    atomic_store(&ring->tail, 0);
    atomic_store(&ring->dropped, 0);
}

bool log_ring_put(log_ring_t *ring, uint32_t instance, uint8_t level, const char *text, uint32_t length)
{
    if (length > LOG_RING_TEXT_MAX) {
        return false;
    }
    uint_fast32_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    uint_fast32_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (head - tail >= LOG_RING_SLOTS) {
        atomic_fetch_add_explicit(&ring->dropped, 1U, memory_order_relaxed);
        return false;
    }
    log_ring_line_t *line = &ring->lines[head % LOG_RING_SLOTS];
    line->instance = instance;
    line->level = level;
    line->length = (uint8_t)length;
    if (length != 0) {
        memcpy(line->text, text, length);
    }
    /* Publishes the slot's contents with the new head. */
    atomic_store_explicit(&ring->head, head + 1U, memory_order_release);
    return true;
}

bool log_ring_take(log_ring_t *ring, log_ring_line_t *out, uint32_t *dropped)
{
    *dropped = (uint32_t)atomic_exchange_explicit(&ring->dropped, 0U, memory_order_relaxed);
    uint_fast32_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    uint_fast32_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    if (head == tail) {
        return false;
    }
    *out = ring->lines[tail % LOG_RING_SLOTS];
    /* Returns the slot to the producer only after it was copied out. */
    atomic_store_explicit(&ring->tail, tail + 1U, memory_order_release);
    return true;
}
