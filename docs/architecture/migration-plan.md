# Migration plan (variant B)

Starts only after the owner accepts a variant. One stage at a time, each a branch from the previous
accepted `eabi`, merged when its check passes; rollback = revert the merge. Size: S, M, L.

| # | Stage | Content | Measurable goal | Roll back if | Size |
|---|---|---|---|---|---|
| 0 | Baseline | tag `52394dd`; board figures (idle, app, REP4, record); decide core dump to the existing partition for K3 | figures recorded per scenario | n/a | S |
| 1 | Data loss and recovery defects | F3, F27, F31 (flush, retry), F32, F29, G1, F24, F1, F2 | each has a failing host test first, then passes | a REP4 check regresses | M |
| 2 | One planned restart | `system_restart(reason)`; flush; forced after deadline; F4, F28 | no planned `esp_restart()` outside it (grep); quarantine no longer traps | restart or Safe Mode smoke fails | S |
| 3 | Transition coordinator | participant table; generalised claim; participants app, GUI, io_worker; sleep, restart, storage mode, OTA; F5-F9 | fault injection "never quiet" gives the defined outcome for every transition | sleep or OTA smoke fails | M |
| 4 | Audio participants | stop flags, confirmed close, capture in sleep admission; F13, F15 | mic off and sleep confirmed closed | audio smoke or alarm latency over 250 ms | S |
| 5 | Network on the contract | rebase N1; one radio state; attempt numbers; netif rollback; mbedTLS options; synchronous stop before OTA and sleep (ARCH-02..05, 08, M1) | host reproductions turn green; hotspot smoke; floor met with REP4 | floor missed or reconnect broken | M |
| 6 | Deadlines and specs | ARCH-06, ARCH-07 in code and docs; DETACHED meaning per service | contract documented before `http` | n/a | S |
| 7 | Budget and test criteria | HEALTH reports phase_min, DMA free; runner asserts the floor per scenario; owner-approved criteria (validation-plan §4); loader threshold | required scenarios measured, all at least 65,536 | a criterion cannot detect an injected leak | M |
| 8 | Clean up | dead code list, ABI leftovers, `main.c` split, stale docs, remaining P2 | no behaviour change; build sizes do not grow | any smoke fails | M |

Temporary adapters: during stage 3 the old `phase`/`command` fields may mirror the coordinator state;
they are removed in the same stage.

N1 is not merged before stage 5. Whether merging N1 counts as a feature is the owner's call.

## Ready to resume features when

1. Every planned transition goes through the coordinator.
2. Every service with async teardown has an explicit state, and a stop that never completes has a tested outcome.
3. All P1 findings are closed with tests.
4. Every required coexistence scenario is measured on the final image and meets the floor.
5. K1-K3 are fixed or explicitly accepted by the owner.
6. A written "add a service" checklist: state, participant, budget row, deadline behaviour.
