/* Deliberately faulting application for physical recovery tests. Never ship it. */
#include <stddef.h>
#include <stdint.h>
#include "rep/rep4.h"

REP4_MANIFEST(rep4_manifest, 0, REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0));
static const rep_core_v1_t *core;
#define UNUSED __attribute__((unused))
static UNUSED volatile uint32_t *const volatile null_data = 0;
static UNUSED void (*const volatile null_code)(void) = 0;
static UNUSED volatile int32_t largest = INT32_MAX;

/* The overflow must be real: no tail call, no warning-as-error. */
#pragma GCC diagnostic ignored "-Winfinite-recursion"
__attribute__((optimize("no-optimize-sibling-calls"))) static UNUSED uint32_t recurse(uint32_t depth)
{
    volatile uint8_t page[512];
    page[0] = (uint8_t)depth;
    return recurse(depth + 1) + page[0];
}

#if FAULT_KIND == 9
/* Not a fault: P0 load on the executor stack. On the way back from a descent
 * deeper than the register windows, each VLA's MOVSP finds its caller's frame
 * spilled and raises the alloca exception, the path of the P0 livelock. */
static volatile uint32_t vla_length = 1;

static uint32_t descend(uint32_t depth)
{
    uint32_t sum = 0;
    if (depth > 0) {
        sum = descend(depth - 1);
    }
    {
        volatile uint8_t buffer[vla_length];
        buffer[0] = (uint8_t)depth;
        sum = sum + buffer[0];
    }
    return sum;
}

static volatile uint32_t descents;

static void fail(void)
{
    for (int round = 0; round < 1000; round++) {
        descents = descents + descend(20);
    }
}
#else
static void fail(void)
{
#if FAULT_KIND == 1
    for (;;) {
    }
#elif FAULT_KIND == 2
    (void)*null_data;
#elif FAULT_KIND == 3
    *null_data = 1;
#elif FAULT_KIND == 4
    __asm__ volatile("ill");
#elif FAULT_KIND == 5
    null_code();
#elif FAULT_KIND == 6
    __asm__ volatile("rsil a2, 15" : : : "a2");
    for (;;) {
    }
#elif FAULT_KIND == 7
    (void)core->log(0, REP_LOG_INFO, "", recurse(0));
#elif FAULT_KIND == 8
    /* Signed overflow: traps only in a --sanitize-undefined desktop build. */
    (void)core->log(0, REP_LOG_INFO, "", (uint32_t)(largest + 1));
#else
#error "Unknown FAULT_KIND"
#endif
}
#endif

static int32_t start(const rep_context_v4_t *context)
{
    rep_handle_t timer;
#if FAULT_KIND == 9
    return core->timer_start(context->instance, 50000, 0, &timer); /* 50 ms */
#else
    return core->timer_start(context->instance, 250000, 0, &timer);
#endif
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    (void)event;
    fail();
#if FAULT_KIND == 9
    return REP_OK;
#else
    return -2;
#endif
}

const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    static const rep_descriptor_v4_t descriptor = {
        REP4_ABI, sizeof(descriptor), NULL, start, on_event, NULL, NULL, NULL, NULL,
    };
    core = table;
    return &descriptor;
}
