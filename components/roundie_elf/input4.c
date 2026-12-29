/* ABI 4 input service v1 (docs/device-services.md section 12.4).
 *
 * The GUI task reports the pointer with roundie_elf_input4_pointer() and
 * roundie_elf_input4_cancel(); applications get coalesced gesture events and
 * read copies. No call from an application reaches the touch controller. */
#include <string.h>
#include "input4_state.h"
#include "manager_private.h"
#include "rep4_struct.h"
#include "roundie_elf_input.h"

#define INPUT_TOPIC 1U

static roundie_lock_t input_lock = ROUNDIE_LOCK_INITIALIZER;
static rep4_input_t input;

static bool subscription_open(void)
{
    return roundie_elf_sub_count(REP_SVC_INPUT, INPUT_TOPIC) != 0;
}

/* Under input_lock: posts the event built by the state when the held
 * subscription is still open. Returns whether the executor needs a wake. */
static bool post_locked(bool built, const rep_event_v4_t *event)
{
    if (!built) {
        return false;
    }
    if (!subscription_open()) {
        rep4_input_release(&input);
        return false;
    }
    return roundie_elf_sub_post_deferred(REP_SVC_INPUT, INPUT_TOPIC, event);
}

/* The wake (a semaphore give) follows the unlock: no FreeRTOS call in a
 * critical section (ESP-IDF freertos_idf.rst). */
void roundie_elf_input4_pointer(bool pressed, int32_t x, int32_t y)
{
    rep_event_v4_t event;
    uint64_t now = (uint64_t)roundie_time_us();
    roundie_lock(&input_lock);
    bool built = pressed ? rep4_input_press(&input, x, y, now, &event) : rep4_input_lift(&input, now, &event);
    bool wake = post_locked(built, &event);
    roundie_unlock(&input_lock);
    if (wake) {
        roundie_elf_wake();
    }
}

void roundie_elf_input4_cancel(void)
{
    rep_event_v4_t event;
    uint64_t now = (uint64_t)roundie_time_us();
    roundie_lock(&input_lock);
    bool wake = post_locked(rep4_input_cancel(&input, now, &event), &event);
    roundie_unlock(&input_lock);
    if (wake) {
        roundie_elf_wake();
    }
}

/* Executor, after the application's suspend callback: a gesture in progress
 * ends with CANCEL (its record waits for the resume) and no new one starts. */
static void input4_suspended(void)
{
    roundie_elf_input4_cancel();
    roundie_lock(&input_lock);
    rep4_input_pause(&input, true);
    roundie_unlock(&input_lock);
}

static void input4_resumed(void)
{
    roundie_lock(&input_lock);
    rep4_input_pause(&input, false);
    roundie_unlock(&input_lock);
}

/* Executor, after the core closed the instance's handles. */
static void input4_stopped(void)
{
    roundie_lock(&input_lock);
    rep4_input_release(&input);
    roundie_unlock(&input_lock);
}

static const roundie_elf_service_ops_t input4_ops = {input4_stopped, input4_suspended, input4_resumed, NULL, NULL};

void roundie_elf_input4_configure(uint16_t width, uint16_t height)
{
    if (width == 0 || height == 0) {
        return;
    }
    rep4_input_t configured;
    rep4_input_configure(&configured, width, height);
    if (roundie_elf_service_add(REP_SVC_INPUT, 0, REP_INPUT_F_POINTER, &roundie_elf_input4_table, &input4_ops)) {
        roundie_lock(&input_lock);
        input = configured;
        roundie_unlock(&input_lock);
    }
}

static int32_t input_describe(uint32_t instance, rep_input_info_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    roundie_lock(&input_lock);
    rep_input_info_t info = input.info;
    roundie_unlock(&input_lock);
    int32_t written = rep4_struct_write(out, sizeof(info), &info, sizeof(info));
    return written < 0 ? written : REP_OK;
}

static int32_t input_subscribe(uint32_t instance, uint32_t flags, rep_handle_t *out)
{
    if (!roundie_elf_app_range(instance, out, sizeof(*out), true) || ((uintptr_t)out & 3U) != 0) {
        return REP_ERR_INVALID;
    }
    *out = 0;
    int32_t result = roundie_elf_caller_check(instance);
    if (result != REP_OK) {
        return result;
    }
    rep_handle_t handle = 0;
    roundie_lock(&input_lock);
    result = rep4_input_admit(&input, flags, subscription_open());
    if (result == REP_OK) {
        result = roundie_elf_sub_open(instance, REP_SVC_INPUT, INPUT_TOPIC, &handle);
    }
    if (result == REP_OK) {
        rep4_input_hold(&input, instance, handle);
    }
    roundie_unlock(&input_lock);
    *out = handle;
    return result;
}

static int32_t input_latest(uint32_t instance, rep_input_pointer_t *out)
{
    if (!roundie_elf_struct_output(instance, out)) {
        return REP_ERR_INVALID;
    }
    rep_input_pointer_t latest;
    roundie_lock(&input_lock);
    bool available = input.held && subscription_open() && input.instance == instance &&
        rep4_input_latest(&input, &latest);
    if (!available) {
        memset(&latest, 0, sizeof(latest));
        latest.struct_size = sizeof(latest);
    }
    roundie_unlock(&input_lock);
    int32_t written = rep4_struct_write(out, sizeof(latest), &latest, sizeof(latest));
    if (written < 0) {
        return written;
    }
    return available ? REP_OK : REP_ERR_UNAVAILABLE;
}

const rep_input_service_v1_t roundie_elf_input4_table = {
    {REP_SVC_INPUT, 1, 0, sizeof(rep_input_service_v1_t), 0},
    input_describe,
    input_subscribe,
    input_latest,
};
