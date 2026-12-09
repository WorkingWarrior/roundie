/* Dispatch benchmark (docs/performance-tracing.md): an application whose
 * event callback does nothing, so a trace or the runtime's counters show the
 * cost of the dispatcher and of a native call alone, apart from any
 * diagnostic application's work. Two sources: a core timer, raised inside
 * the executor, and motion samples (when present), posted by the sampler
 * task. Every callback returns at once; on_event takes no branch. */
#include "rep/rep4.h"
#include "rep/rep4_motion.h"

REP4_MANIFEST(rep4_manifest, 0,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_MOTION, 1, 0));

/* The runtime's minimum timer period (CONFIG_ROUNDIE_REP4_TIMER_MIN_PERIOD_US). */
#define TIMER_PERIOD_US 50000U

static const rep_core_v1_t *core;
static rep_handle_t timer;
static rep_handle_t subscription;

static int32_t init(const rep_context_v4_t *context)
{
    if (context->abi != REP4_ABI || context->struct_size < sizeof(*context)) {
        return REP_ERR_INVALID;
    }
    return REP_OK;
}

static int32_t start(const rep_context_v4_t *context)
{
    int32_t result = core->timer_start(context->instance, TIMER_PERIOD_US, 0, &timer);
    if (result != REP_OK) {
        return result;
    }
    rep_service_info_t info = {0};
    info.struct_size = sizeof(info);
    if (core->service_info(context->instance, REP_SVC_MOTION, &info) != REP_OK || info.state != REP_SVC_PRESENT) {
        return REP_OK;
    }
    const void *table = (const void *)0;
    if (core->service_get(context->instance, REP_SVC_MOTION, 1, 0, &table) != REP_OK || table == (const void *)0) {
        return REP_OK;
    }
    const rep_motion_service_v1_t *motion = table;
    rep_motion_info_t limits = {0};
    limits.struct_size = sizeof(limits);
    if (motion->describe(context->instance, &limits) != REP_OK) {
        return REP_OK;
    }
    /* Accelerometer only at the shortest period: the most events. */
    (void)motion->subscribe(context->instance, REP_MOTION_SENSOR_ACCEL, limits.period_min_us, &subscription);
    return REP_OK;
}

static int32_t on_event(const rep_context_v4_t *context, const rep_event_v4_t *event)
{
    (void)context;
    (void)event;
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
    if (subscription != 0) {
        (void)core->handle_close(context->instance, subscription);
        subscription = 0;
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
    if (table == (const void *)0 || table->header.service != REP_SVC_CORE || table->header.major != 1 ||
        table->header.struct_size < sizeof(*table)) {
        return (const void *)0;
    }
    core = table;
    return &descriptor;
}
