#include "roundie_transition.h"

static void undo_all(roundie_transition_t *transition)
{
    size_t requested = transition->current + (transition->requested ? 1U : 0U);
    for (size_t index = requested; index-- > 0;) {
        const roundie_step_t *step = &transition->steps[index];
        if (step->undo != NULL) {
            step->undo(transition->context, transition->epoch);
        }
    }
    transition->current = 0;
    transition->requested = false;
    transition->state = ROUNDIE_TRANSITION_ABORTED;
}

static roundie_transition_state_t abort_at(roundie_transition_t *transition, size_t index, bool timed_out)
{
    transition->reason = transition->steps[index].name;
    transition->timed_out = timed_out;
    undo_all(transition);
    return transition->state;
}

bool roundie_transition_start(roundie_transition_t *transition, const roundie_step_t *steps, size_t count,
                              void *context, roundie_transition_timeout_t on_timeout)
{
    if (transition->state == ROUNDIE_TRANSITION_RUNNING || transition->state == ROUNDIE_TRANSITION_READY ||
        count > 32U) {
        return false;
    }
    uint32_t epoch = transition->epoch + 1U;
    *transition = (roundie_transition_t){
        .steps = steps,
        .context = context,
        .count = count,
        .on_timeout = on_timeout,
        .state = ROUNDIE_TRANSITION_RUNNING,
        .epoch = epoch != 0 ? epoch : 1U, /* 0 is "never acknowledged" */
    };
    return true;
}

roundie_transition_state_t roundie_transition_run(roundie_transition_t *transition, int64_t now_us)
{
    if (transition->state != ROUNDIE_TRANSITION_RUNNING) {
        return transition->state;
    }
    while (transition->current < transition->count) {
        const roundie_step_t *step = &transition->steps[transition->current];
        if (!transition->requested) {
            transition->requested = true;
            transition->deadline_us = now_us + (int64_t)step->deadline_ms * 1000;
            if (step->request != NULL) {
                step->request(transition->context, transition->epoch);
            }
        }
        roundie_step_result_t result = step->poll(transition->context, transition->epoch);
        if (result == ROUNDIE_STEP_REFUSED) {
            return abort_at(transition, transition->current, false);
        }
        if (result != ROUNDIE_STEP_DONE) {
            if (now_us < transition->deadline_us) {
                return transition->state;
            }
            if (transition->on_timeout == ROUNDIE_TRANSITION_ABORT) {
                return abort_at(transition, transition->current, true);
            }
            transition->forced |= 1U << transition->current;
        }
        transition->current++;
        transition->requested = false;
    }
    /* A later step may have let an earlier service start again. */
    if (transition->on_timeout == ROUNDIE_TRANSITION_ABORT) {
        for (size_t index = 0; index < transition->count; index++) {
            if (transition->steps[index].poll(transition->context, transition->epoch) != ROUNDIE_STEP_DONE) {
                return abort_at(transition, index, false);
            }
        }
    }
    transition->state = ROUNDIE_TRANSITION_READY;
    return transition->state;
}

void roundie_transition_cancel(roundie_transition_t *transition)
{
    if (transition->state != ROUNDIE_TRANSITION_RUNNING && transition->state != ROUNDIE_TRANSITION_READY) {
        return;
    }
    transition->reason = NULL;
    transition->timed_out = false;
    undo_all(transition);
}
