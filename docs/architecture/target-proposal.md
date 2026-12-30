# Target architecture: variants and recommendation

Proposal, not a decision. Nothing here is implemented. Costs marked INFERENCE are estimates by analogy
with measured components ([evidence/build-sizes.md](evidence/build-sizes.md)).

## 1. Diagnosis

| Question | Answer |
|---|---|
| Is the foundation wrong? | No. The application core (instances, handles, holds, quarantine, one executor, native ELF), LVGL in one task and worker tasks for blocking calls show no structural defect in this audit. |
| Why does work go in circles? | (1) No agreed rule for when a permanent resource is allocated, so init moved four times. (2) The memory gate is one boot-time number that no scenario owns, and tests compare global heap. (3) No common way to stop services before a system transition, so each service adds hand-written steps and new races. |
| Is memory still the crisis? | Not for what exists: worst measured 96,140 B against a 65,536 B floor. It is unproven for the product combination and for 1.75C. |

## 2. Variants

### A. Point fixes, same structure

```
 power_manager ──► ELF, GUI, io_worker, network (one hand-written step each)
 ota_diagnostics ─► storage claim          GUI loop ──► network block
 8 planned restart sites
```

Fix F3, F4, ARCH-02/03/05 and the P2 list where they are.

### B. Consolidate the existing System Core (recommended)

```
                 request (power menu, RW1, RS1, RO1, alarm, idle)
                                  │
                     system_worker: transition coordinator
          BLOCK ─► QUIESCE ─► ACK (deadline) ─► COMMIT | ABORT ─► RESTORE
                                  │  static table of participants
   ┌───────────┬──────────┬───────┴──┬───────────┬─────────────┐
 app runtime   GUI park   audio out  audio in    network       storage/io_worker (last)
                                  │
                     one system_restart(reason): flush settings, restart
```

### C. Deep reorganisation: one system actor

```
 all events ──► one System task: every service a state machine, one queue, one resource broker
                      │ blocking IDF calls still need helper tasks
                 drivers, Flash, radio
```

## 3. Comparison

| Criterion | A | B | C |
|---|---|---|---|
| Responsibility boundaries | unchanged, spread over 7+ files | transitions in one module; services own their state | cleanest on paper |
| Dependencies | power_manager knows every service | services register a port; coordinator knows none by name | all services depend on the actor |
| Memory ownership | unchanged | lifetime classes and budget table, no new allocator | central broker |
| Concurrency | unchanged, races fixed one by one | same tasks; transitions serialised in one place | rewritten; new ordering and starvation risks |
| Service lifecycle | per service, booleans | small state set OFF/STARTING/ON/STOPPING/FAULT for services with async teardown | full state machines everywhere |
| Errors and timeouts | ad hoc | explicit: sleep aborts, user restart forced, OTA refuses | explicit |
| ABI | only the leak and limit fixes | same as A, plus deadline/cancel convention for future operations | likely redesign |
| Internal RAM | 0 | under 1 KB (INFERENCE) | +4 to 12 KB: at least one more stack; Flash-writing stacks must be internal (INFERENCE from current stacks 12,288) |
| PSRAM / Flash | 0 | 0 / a few KB (INFERENCE) | 0 / tens of KB (INFERENCE) |
| CPU, energy | 0 | no polling added; bounded wait before sleep only | extra queue hop for every event |
| Latency | 0 | sleep/restart wait up to the deadline when a service is slow | higher, shared queue |
| Implementation size | small | medium: power_manager, power_gui, recovery/ota diagnostics, main.c, claim, audio, network | large: most of `main/` and `roundie_elf/manager.c` |
| Regression risk | low per fix, repeats with each service | medium, staged, each stage revertible | high, long unstable period |
| Maintenance | grows with each service | adding a service = one participant plus its budget row | framework to maintain |
| HTTP, streaming, later services | each re-solves sleep/OTA/restart | plug into the contract | possible, at rewrite cost |
| Migration | none | incremental from current code | parallel architecture for a long time |

**Recommendation: B.** A leaves the cause of the recurring problems in place. C removes no finding that
B does not remove, and must still keep helper tasks for `esp_wifi_init`, Flash writes and OTA.
C becomes worth reconsidering only if, after B, adding HTTP still needs edits inside the coordinator.

## 4. Variant B in detail

**Transition participant** (static table, plain C, no framework):

```c
typedef struct {
    void (*block)(uint32_t epoch, transition_t t);   /* refuse new work; idempotent; never waits */
    bool (*quiet)(uint32_t epoch);                   /* acknowledged: state query */
    void (*unblock)(uint32_t epoch);                 /* abort or resume; idempotent */
    uint32_t deadline_ms;
    bool required;                                   /* sleep aborts if not quiet */
} participant_t;
```

- One transition at a time; it replaces the `phase` + `command` pair and generalises the existing OTA storage claim.
- A timeout is never treated as "stopped". Sleep: abort and report. User restart, Safe Mode, storage mode:
  force after the deadline (restart is the recovery from quarantine). OTA: refuse BEGIN.
- Fault paths (display dead, watchdog) keep calling `esp_restart()` directly and do not depend on the coordinator.
- Participants wake the coordinator when quiet; no polling loop beyond the existing one.

**Service state:** published before the first driver call; a failed teardown is FAULT, not OFF.

**Events:** signal (coalescible), state (latest value), ordered history (tagged with an attempt or
generation number), exactly-once (ABI 4 operation completion, already there). Fix each mechanism to the
semantics it needs; do not replace them with queues.

**Operations:** one absolute deadline created by the outermost caller and passed down; cancellation flows
down, completion flows up only after the lower layer stopped using buffers. Instance end never waits for
the radio (keep `device-services.md` §8.4, change §12.14.9).

**Memory:** rules of [resource-model.md](resource-model.md). Permanent allocations at one boot point.

**Code organisation:** move GUI loop, system_worker body and settings persistence out of `main.c`; give the
`packages` upcalls an explicit port struct. Splitting `roundie_elf/manager.c` is not required.

**ABI (not frozen; each needs owner approval):** report real limits and give subscriptions their own pool;
fix G1; take the pointer out of `rep_draw_frame_t`; delete dead fields, majors and revocation unless a
consumer is named; decide on streaming/progress before HTTP.

**Not proposed:** new task, event bus, service manager, allocator, process isolation.

**Existing decisions assessed:** native ELF and the single Application Executor stay (no evidence against
them beyond the 16 KiB code/data limits); LVGL stays; the service split and worker model stay.
