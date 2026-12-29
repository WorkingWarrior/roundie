#pragma once
/* Application log lines between the executor and the line's output
 * (docs/device-services.md section 11, "Blocking"): the log functions of the
 * application tables only copy the line here; the system worker that owns
 * console output (io_worker on the board) writes it later. Writing a line to
 * the console waits for the UART (about 10 ms per line at 115200 baud on the
 * 1.85B), which an ABI function must never do.
 *
 * Single producer (the executor), single consumer (the draining worker); no
 * lock. A full ring drops the line and counts it; the consumer reports the
 * count with the next line it takes. Pure logic, host-tested. */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define LOG_RING_SLOTS 32U       /* a power of two */
#define LOG_RING_TEXT_MAX 160U   /* REP_LOG_MAX_BYTES, the ABI 1-3 limit too */

typedef struct {
    uint32_t instance;
    uint8_t level;               /* REP_LOG_* */
    uint8_t length;
    char text[LOG_RING_TEXT_MAX];
} log_ring_line_t;

typedef struct {
    log_ring_line_t lines[LOG_RING_SLOTS];
    atomic_uint_fast32_t head;   /* written by the producer */
    atomic_uint_fast32_t tail;   /* written by the consumer */
    atomic_uint_fast32_t dropped; /* producer adds, consumer takes */
} log_ring_t;

void log_ring_init(log_ring_t *ring);
/* Producer. false: the ring is full or the line too long, nothing copied. */
bool log_ring_put(log_ring_t *ring, uint32_t instance, uint8_t level, const char *text, uint32_t length);
/* Consumer. false: empty. *dropped is the number of lines dropped since the
 * previous take, reported once. */
bool log_ring_take(log_ring_t *ring, log_ring_line_t *out, uint32_t *dropped);
