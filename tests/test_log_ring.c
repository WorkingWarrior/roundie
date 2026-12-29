/* Application log ring (components/roundie_elf/log_ring.c): order, the full
 * ring drops and counts, the count is reported once, wrap-around, and a
 * producer and a consumer thread against each other. Host unit test under
 * ASan/UBSan. */
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "../components/roundie_elf/log_ring.h"

static log_ring_t ring;
static uint32_t refused; /* producer thread: puts refused by a full ring */

static void put_number(uint32_t number)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "line %u", (unsigned)number);
    assert(log_ring_put(&ring, 7, 2, text, (uint32_t)length));
}

static void expect_number(uint32_t number, uint32_t dropped_expected)
{
    log_ring_line_t line;
    uint32_t dropped = 99;
    char text[16];
    int length = snprintf(text, sizeof(text), "line %u", (unsigned)number);
    assert(log_ring_take(&ring, &line, &dropped));
    assert(dropped == dropped_expected);
    assert(line.instance == 7 && line.level == 2 && line.length == (uint8_t)length);
    assert(memcmp(line.text, text, (size_t)length) == 0);
}

static void *producer(void *argument)
{
    (void)argument;
    for (uint32_t number = 0; number < 200000; number++) {
        char text[16];
        int length = snprintf(text, sizeof(text), "line %u", (unsigned)number);
        while (!log_ring_put(&ring, 7, 2, text, (uint32_t)length)) {
            refused++; /* full: counted as a drop; retried */
        }
    }
    return NULL;
}

int main(void)
{
    log_ring_line_t line;
    uint32_t dropped = 99;
    log_ring_init(&ring);
    assert(!log_ring_take(&ring, &line, &dropped) && dropped == 0);

    /* Too long: refused without a copy, not counted as a drop. */
    char longest[LOG_RING_TEXT_MAX + 1];
    memset(longest, 'x', sizeof(longest));
    assert(!log_ring_put(&ring, 7, 2, longest, LOG_RING_TEXT_MAX + 1U));
    assert(log_ring_put(&ring, 7, 2, longest, LOG_RING_TEXT_MAX));
    assert(log_ring_take(&ring, &line, &dropped) && dropped == 0 && line.length == LOG_RING_TEXT_MAX);
    assert(log_ring_put(&ring, 7, 2, "", 0));
    assert(log_ring_take(&ring, &line, &dropped) && line.length == 0);

    /* Full: the next lines are dropped and counted; order is kept. */
    for (uint32_t number = 0; number < LOG_RING_SLOTS; number++) {
        put_number(number);
    }
    assert(!log_ring_put(&ring, 7, 2, "lost", 4));
    assert(!log_ring_put(&ring, 7, 2, "lost", 4));
    expect_number(0, 2);
    expect_number(1, 0); /* reported once */
    put_number(LOG_RING_SLOTS); /* two slots were freed */
    put_number(LOG_RING_SLOTS + 1U);
    assert(!log_ring_put(&ring, 7, 2, "lost", 4));
    for (uint32_t number = 2; number <= LOG_RING_SLOTS + 1U; number++) {
        expect_number(number, number == 2 ? 1U : 0U);
    }
    assert(!log_ring_take(&ring, &line, &dropped) && dropped == 0);

    /* Wrap-around many times with a concurrent consumer: every line, in order. */
    pthread_t thread;
    assert(pthread_create(&thread, NULL, producer, NULL) == 0);
    uint32_t expected = 0;
    uint32_t reported = 0;
    while (expected < 200000) {
        bool taken = log_ring_take(&ring, &line, &dropped);
        reported += dropped;
        if (taken) {
            char text[16];
            int length = snprintf(text, sizeof(text), "line %u", (unsigned)expected);
            assert(line.length == (uint8_t)length && memcmp(line.text, text, (size_t)length) == 0);
            expected++;
        }
    }
    assert(pthread_join(thread, NULL) == 0);
    assert(!log_ring_take(&ring, &line, &dropped));
    reported += dropped;
    assert(reported == refused);
    puts("log ring: OK");
    return 0;
}
