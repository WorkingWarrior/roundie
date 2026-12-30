/* Every ordering of completion, refusal, deadline, cancel, rollback and late
 * acknowledgement of three ordered steps (roundie_transition.h). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "roundie_transition.h"

#define STEPS 3
#define NEVER 99

typedef enum { ACK, REFUSE, REGRESS, STALE, KINDS } kind_t;

typedef struct {
    kind_t kind;
    int delay; /* passes after the request */
} script_t;

static struct {
    script_t script[STEPS];
    int pass;
    int requested_at[STEPS]; /* -1: not requested */
    int requests[STEPS];
    int undos[STEPS];
    int undo_order[STEPS];
    int undo_count;
    int polls_done[STEPS];
    uint32_t epoch;
} fake;

static void request(int index, uint32_t epoch)
{
    assert(epoch == fake.epoch && fake.requests[index] == 0);
    for (int earlier = 0; earlier < index; earlier++) {
        assert(fake.requests[earlier] == 1); /* dependency order */
    }
    fake.requests[index]++;
    fake.requested_at[index] = fake.pass;
}

static roundie_step_result_t poll(int index, uint32_t epoch)
{
    const script_t *script = &fake.script[index];
    assert(fake.requested_at[index] >= 0);
    if (script->delay == NEVER || fake.pass - fake.requested_at[index] < script->delay) {
        return ROUNDIE_STEP_PENDING;
    }
    switch (script->kind) {
    case REFUSE:
        return ROUNDIE_STEP_REFUSED;
    case REGRESS: /* quiet once, then busy again */
        return fake.polls_done[index]++ == 0 ? ROUNDIE_STEP_DONE : ROUNDIE_STEP_PENDING;
    case STALE: { /* acknowledges the previous transition only */
        const uint32_t acknowledged = fake.epoch - 1U;
        return epoch == acknowledged ? ROUNDIE_STEP_DONE : ROUNDIE_STEP_PENDING;
    }
    default:
        return ROUNDIE_STEP_DONE;
    }
}

static void undo(int index, uint32_t epoch)
{
    assert(epoch == fake.epoch && fake.requests[index] == 1 && fake.undos[index] == 0);
    fake.undos[index]++;
    fake.undo_order[fake.undo_count++] = index;
}

#define STEP(n)                                                                                      \
    static void request##n(void *c, uint32_t e) { (void)c; request(n, e); }                          \
    static roundie_step_result_t poll##n(void *c, uint32_t e) { (void)c; return poll(n, e); }        \
    static void undo##n(void *c, uint32_t e) { (void)c; undo(n, e); }
STEP(0)
STEP(1)
STEP(2)

static const roundie_step_t steps[STEPS] = {
    {"a", request0, poll0, undo0, 3},
    {"b", request1, poll1, undo1, 3},
    {"c", request2, poll2, undo2, 3},
};

static roundie_transition_t transition;
static unsigned long cases;

static void check(const script_t script[STEPS], roundie_transition_timeout_t policy, int cancel_at)
{
    uint32_t epoch = transition.epoch + 1U;
    memset(&fake, 0, sizeof(fake));
    memcpy(fake.script, script, sizeof(fake.script));
    memset(fake.requested_at, -1, sizeof(fake.requested_at));
    fake.epoch = epoch;
    assert(roundie_transition_start(&transition, steps, STEPS, NULL, policy));
    assert(!roundie_transition_start(&transition, steps, STEPS, NULL, policy)); /* one at a time */
    roundie_transition_state_t state = ROUNDIE_TRANSITION_RUNNING;
    bool cancelled = false;
    for (fake.pass = 0; state == ROUNDIE_TRANSITION_RUNNING; fake.pass++) {
        assert(fake.pass < 20); /* bounded by the deadlines, 3 ms each */
        if (fake.pass == cancel_at) {
            roundie_transition_cancel(&transition);
            state = transition.state;
            cancelled = true;
            break;
        }
        state = roundie_transition_run(&transition, (int64_t)fake.pass * 1000);
    }
    cases++;
    if (state == ROUNDIE_TRANSITION_ABORTED) {
        int requested = 0;
        for (int index = 0; index < STEPS; index++) {
            assert(fake.undos[index] == fake.requests[index]);
            requested += fake.requests[index];
        }
        assert(fake.undo_count == requested);
        for (int index = 0; index < fake.undo_count; index++) {
            assert(fake.undo_order[index] == requested - 1 - index); /* reverse */
        }
        assert(cancelled == (transition.reason == NULL));
        if (policy == ROUNDIE_TRANSITION_FORCE && !cancelled) {
            /* A forced transition only stops on a refusal. */
            bool refused = false;
            for (int index = 0; index < STEPS; index++) {
                refused = refused || (fake.requests[index] && script[index].kind == REFUSE);
            }
            assert(refused && !transition.timed_out);
        }
    } else {
        assert(state == ROUNDIE_TRANSITION_READY && fake.undo_count == 0);
        for (int index = 0; index < STEPS; index++) {
            assert(fake.requests[index] == 1);
            bool forced = (transition.forced >> index) & 1U;
            if (policy == ROUNDIE_TRANSITION_ABORT) {
                /* Committed sleep: every step really quiet, nothing forced. */
                assert(!forced && script[index].kind == ACK && script[index].delay <= 3);
            } else if (script[index].kind == STALE || script[index].delay > 3) {
                assert(forced); /* a timeout or an old acknowledgement is not DONE */
            }
        }
        /* After waking, or a failed commit: everything is undone in reverse. */
        roundie_transition_cancel(&transition);
        assert(transition.state == ROUNDIE_TRANSITION_ABORTED && fake.undo_count == STEPS);
        assert(fake.undo_order[0] == 2 && fake.undo_order[1] == 1 && fake.undo_order[2] == 0);
    }
    roundie_transition_cancel(&transition); /* idempotent */
    for (int index = 0; index < STEPS; index++) {
        assert(fake.undos[index] <= 1);
    }
}

int main(void)
{
    static const int delays[] = {0, 1, 3, 4, NEVER};
    enum { CHOICES = KINDS * 5 };
    for (int a = 0; a < CHOICES; a++) {
        for (int b = 0; b < CHOICES; b++) {
            for (int c = 0; c < CHOICES; c++) {
                const int choice[STEPS] = {a, b, c};
                script_t script[STEPS];
                for (int index = 0; index < STEPS; index++) {
                    script[index] = (script_t){(kind_t)(choice[index] / 5), delays[choice[index] % 5]};
                }
                for (int cancel_at = 0; cancel_at <= 12; cancel_at++) {
                    check(script, ROUNDIE_TRANSITION_ABORT, cancel_at == 12 ? -1 : cancel_at);
                    check(script, ROUNDIE_TRANSITION_FORCE, cancel_at == 12 ? -1 : cancel_at);
                }
            }
        }
    }
    printf("transition: OK, %lu cases\n", cases);
    return 0;
}
