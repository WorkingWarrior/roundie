#pragma once
/* Ordered transition steps (docs/architecture/target-proposal.md section 4):
 * one system transition at a time (sleep, restart, USB storage, Safe Mode).
 * The array order is the dependency order. The owner calls
 * roundie_transition_run() on each pass; nothing here blocks. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    ROUNDIE_STEP_PENDING, /* not acknowledged yet */
    ROUNDIE_STEP_DONE,    /* the service is quiet for this epoch */
    ROUNDIE_STEP_REFUSED, /* it will not become quiet: abort */
} roundie_step_result_t;

typedef struct {
    const char *name;
    /* Refuse new work and start stopping. Must not wait. May be NULL. */
    void (*request)(void *context, uint32_t epoch);
    /* A state query. An acknowledgement of an older epoch is not DONE. */
    roundie_step_result_t (*poll)(void *context, uint32_t epoch);
    /* Reverse of request, also after a partial or unacknowledged one. May be NULL. */
    void (*undo)(void *context, uint32_t epoch);
    uint32_t deadline_ms;
} roundie_step_t;

typedef enum {
    ROUNDIE_TRANSITION_ABORT, /* sleep: a step past its deadline undoes all */
    ROUNDIE_TRANSITION_FORCE, /* restart, USB storage, Safe Mode: go on; a
                                 timeout is not an acknowledgement, the commit
                                 must make Flash safe itself (main/restart.c) */
} roundie_transition_timeout_t;

typedef enum {
    ROUNDIE_TRANSITION_IDLE,
    ROUNDIE_TRANSITION_RUNNING,
    ROUNDIE_TRANSITION_READY,   /* every step passed: commit now */
    ROUNDIE_TRANSITION_ABORTED, /* every requested step is undone */
} roundie_transition_state_t;

typedef struct {
    const roundie_step_t *steps;
    void *context;
    size_t count;
    size_t current;
    bool requested; /* the current step */
    roundie_transition_timeout_t on_timeout;
    roundie_transition_state_t state;
    uint32_t epoch;
    int64_t deadline_us;
    uint32_t forced;    /* bit per step that went on without DONE */
    const char *reason; /* ABORTED: the step that aborted, NULL after cancel */
    bool timed_out;     /* ABORTED: by its deadline */
} roundie_transition_t;

/* false: a transition is already running or ready. count <= 32. */
bool roundie_transition_start(roundie_transition_t *transition, const roundie_step_t *steps, size_t count,
                              void *context, roundie_transition_timeout_t on_timeout);
/* Advances as far as acknowledgements allow. Before READY every step is polled
 * once more: one that is no longer quiet aborts an ABORT transition. */
roundie_transition_state_t roundie_transition_run(roundie_transition_t *transition, int64_t now_us);
/* From RUNNING or READY (also after a sleep, or a commit that failed): undoes
 * the requested steps in reverse order. */
void roundie_transition_cancel(roundie_transition_t *transition);
