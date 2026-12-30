# Migration plan (variant B)

The owner approved variant B and this plan on 2026-12-30. One stage at a time, each a branch from the previous
accepted `eabi`, merged when its check passes; rollback = revert the merge. Size: S, M, L.

| # | Stage | Content | Measurable goal | Roll back if | Size |
|---|---|---|---|---|---|
| 0 | Gate and baseline | owner decides the gate and the test criteria; lifetime table; per-subsystem accounting in HEALTH (`phase_min`, largest, DMA free); baseline figures; core dump to the existing partition for K3 | every later stage is judged by the same figures; a detected injected leak | a criterion misses the injected leak | S |
| 1 | Restart, persistence, lock-outs (small, separately verified changes) | F3, F27, F31, R1, F4, F28, F32, F29, G1, F24, F1, F2; `system_restart_planned` with flush and flash-idle wait, separate `system_restart_fault`; test R2 (restart during a write loop, about 200 times) | host test fails first, then passes; no planned `esp_restart()` outside the function; no Safe Mode latch in the R2 loop | restart, Safe Mode or REP4 smoke fails | M |
| 2 | Ordered transition steps | extend the existing sleep state machine for sleep, restart, storage mode, Safe Mode; F5-F9 | "never quiet" fault on each step gives the defined outcome | sleep smoke fails | M |
| 3 | Audio including capture | stop flags, confirmed close, capture in sleep admission; F13, F15 | mic off and sleep confirmed closed; alarm within 250 ms | audio smoke fails | S |
| 4 | Deadline and detached-POST rules | ARCH-06, ARCH-07 in the specification | written before the network code changes | n/a | S |
| 5 | Network | rebase N1; one radio state; attempt numbers; netif rollback; mbedTLS options; ARCH-02, 03, 05, 08, M1; join the ordered steps | host reproductions turn green; hotspot smoke; floor met with TLS and REP4 | floor missed or reconnect broken | M |
| 6 | OTA admission | storage claim plus network block, acknowledged before `esp_ota_begin` (ARCH-04); OTA self-test threshold | radio confirmed off before BEGIN | OTA or rollback smoke fails | S |
| 7 | Clean up | dead code list, ABI leftovers and limits, `main.c` split, stale docs, remaining P2 | no behaviour change; build sizes do not grow | any smoke fails | M |

Owner's conditions: stage 0 first shows that the measuring tools and tests can fail. Stage 2 has
deterministic tests of every ordering of completion, timeout, cancel, rollback and late acknowledgement.
Stages 5 and 6 may be implemented apart but share one integration gate before N1 enters `eabi`: no
`eabi` image may start an OTA without a confirmed network stop. Public ABI semantic changes need the
owner's approval first.

N1's own defects (ARCH-02, 03, 05 and the mbedTLS options) do not depend on the transition work and can be
fixed on its branch with host tests at any time after approval. N1 merges at stage 5, not before.
Its copy of `device-services.md` §12.14.9 (an instance counts as unloaded only after the radio is released) is
superseded by §12.14.8 and must not come back with the merge.

Temporary adapters: during stage 2 the old `phase`/`command` fields may mirror the step state;
they are removed in the same stage.

## Ready to resume features when

1. Every planned transition goes through the ordered steps.
2. Every service with async teardown has an explicit state, and a stop that never completes has a tested outcome.
3. All P1 findings are closed with tests.
4. Every required coexistence scenario is measured on the final image and meets the floor.
5. K1-K3 are fixed or explicitly accepted by the owner.
6. A written "add a service" checklist: state, ordered step, budget row, deadline behaviour.
