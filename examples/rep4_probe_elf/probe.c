/* Minimal ABI 4 application (docs/device-services.md, sections 3.2 and 12.1).
 * It imports nothing: core arrives as the entry argument, every other service
 * through core->service_get. libgcc is linked into the ELF, so the 64-bit
 * division below binds no firmware symbol.
 *
 * REP4_TEST_VARIANT selects negative builds for the loader tests:
 *   0 valid, 1 firmware import, 2 ABI 3 table import, 3 ABI 5 metadata,
 *   4 manifest without core. */
#include "rep/rep4.h"

#ifndef REP4_TEST_VARIANT
#define REP4_TEST_VARIANT 0
#endif

#if REP4_TEST_VARIANT == 3
__attribute__((used, section(".rep.abi"), aligned(4)))
const uint32_t rep4_manifest[3] = {REP4_MANIFEST_MAGIC, 5, 12};
#elif REP4_TEST_VARIANT == 4
REP4_MANIFEST(rep4_manifest, 0, REP4_USE(REP_SVC_TIME, 1, 0));
#else
REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_TIME, 1, 0));
#endif

#if REP4_TEST_VARIANT == 1
extern void esp_restart(void);
#elif REP4_TEST_VARIANT == 2
extern const uint32_t rep_abi_v3[];
#endif

static const rep_core_v1_t *core;
static rep_handle_t timer;
static uint32_t ticks;
static uint32_t mean_period_us;

static void log_text(uint32_t instance, const char *text, uint32_t length)
{
    (void)core->log(instance, REP_LOG_INFO, text, length);
}

static int32_t init(const rep_context_v4_t *context)
{
    if (context->abi != REP4_ABI || context->struct_size < sizeof(*context)) {
        return REP_ERR_INVALID;
    }
#if REP4_TEST_VARIANT == 1
    esp_restart();
#elif REP4_TEST_VARIANT == 2
    if (rep_abi_v3[0] == 0) {
        return REP_ERR_INVALID;
    }
#endif
    static const char text[] = "rep4 probe init";
    log_text(context->instance, text, sizeof(text) - 1);
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    return core->timer_start(context->instance, 1000000, 0, &timer);
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    if (event->service != REP_SVC_CORE || event->kind != REP_CORE_EVENT_TIMER || event->handle != timer) {
        return REP_OK;
    }
    ticks++;
    uint64_t now = 0;
    if (core->monotonic_us(context->instance, &now) == REP_OK) {
        /* A 64-bit division by a run-time value: __udivdi3 from the
         * statically linked libgcc, not from firmware. */
        mean_period_us = (uint32_t)(now / ticks);
    }
    return REP_OK;
}

static int32_t suspend(const rep_context_v4_t *context)
{
    (void)context;
    return REP_OK;
}

static int32_t resume(const rep_context_v4_t *context)
{
    (void)context;
    return REP_OK;
}

static int32_t stop(const rep_context_v4_t *context)
{
    if (mean_period_us > 2000000) {
        static const char text[] = "rep4 probe timer late";
        log_text(context->instance, text, sizeof(text) - 1);
    }
    int32_t result = core->handle_close(context->instance, timer);
    timer = 0;
    return result;
}

static int32_t destroy(const rep_context_v4_t *context)
{
    (void)context;
    return REP_OK;
}

static const rep_descriptor_v4_t descriptor = {
    REP4_ABI, sizeof(rep_descriptor_v4_t), init, start, on_event, suspend, resume, stop, destroy,
};

__attribute__((visibility("default")))
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    if (table == NULL || table->header.service != REP_SVC_CORE || table->header.major != 1 ||
        table->header.struct_size < sizeof(*table)) {
        return NULL;
    }
    core = table;
    return &descriptor;
}
