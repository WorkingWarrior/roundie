# Current state (audit A0)

Audit date: 2026-12-30. Code: `eabi` `52394dd`. Network service: `claude/network-n1` `d2c4f73`, **not merged**.
ESP-IDF v6.1 `fff9895c`. Labels: VERIFIED, DECISION, INFERENCE, HYPOTHESIS, PENDING.
Nothing in this audit was run on a board; board figures are quoted from existing project documents.

## 1. Baseline to return to (VERIFIED: asgard inventory of 2026-12-30, git)

| Item | Value |
|---|---|
| Source | `eabi` `52394dd` |
| Board 1.85B | `rep` 0.3.278 in both OTA slots, VALID, no Safe Mode, board lock free. Built from `a9de6fe` plus the changes later committed as `2260323` and `debcae4` (code equals `52394dd`) |
| Image | app ELF SHA-256 `d34da94aa186a8a1a1d48660e1d9441fca0f17f01001c6be9445e481b9d67c98` |
| Not merged | `claude/network-n1` `d2c4f73` (smoke partial: REP4 with network and a real connection not run) |
| Never merge | `claude/project-thread-qfvme1` (measurement spike) |
| `main` | `e62fee6`, behind `eabi` |
| Only on asgard | `backup/bsp-before-reorder` (3 commits), `lvgl-psram-pool` (1), `newdel` (1), uncommitted `AGENTS.md` |

## 2. Architecture as built

```
 applications (native ELF, one instance)
        | ABI 4 run-time tables, handles, one terminal event per operation
 +------v--------------------- roundie_elf -------------------------------+
 | executor task (core 1) | core: instance, handles, holds, quarantine    |
 | services: storage power display motion input draw ui random deadline   |
 |           audio_out audio_in                                           |
 +------+------------------------------------------------+----------------+
        |                                                |
 +------v---- main (composition and most policy) --------v----------------+
 | GUI/LVGL loop | system_worker (USB, OTA, power, NVS) | io_worker (FS,  |
 | motion task   | power manager | diagnostics          | launcher)       |
 +------+----------------+---------------+----------------+---------------+
        |                |               |                |
   launcher/face    packages/storage   ota/boot_guard   audio, board (HAL)
```

The application layer is well bounded (VERIFIED by reading): copy-in ownership, generation-checked
handles, holds with a bounded wait, quarantine instead of unsafe free. The layer above it is not:

| Responsibility | Where it lives today | Label |
|---|---|---|
| Sleep, restart, Safe Mode, storage mode, OTA admission | `power_manager.c`, `power_gui.c`, `recovery_diagnostics.c`, `ota_diagnostics.c`, `app_runtime.c`, `main.c`, storage claim, ELF | VERIFIED |
| Planned restart | 8 separate call sites, different checks each | VERIFIED |
| Boot, GUI loop, system worker body, motion sampler, settings persistence | all in `main/main.c` (2395 lines) | VERIFIED |
| Lifecycle, core ABI, service registry, telemetry, loader | all in `roundie_elf/manager.c` (1620 lines) | VERIFIED |
| `packages` to `main` | link-time upcalls, a cycle CMake does not show | VERIFIED |

Lifecycle of each service and every transition path: [evidence/lifecycle-concurrency.md](evidence/lifecycle-concurrency.md) section 2.
Tasks, stacks, queues, locks, ISRs, timers, dependencies, boot order: [evidence/inventory.md](evidence/inventory.md).

## 3. Contradictions with existing documents

| Document | Contradiction | Label |
|---|---|---|
| `device-services.md` §8.4 vs §12.14.9 | operations never delay unload / unload waits for the radio | VERIFIED |
| `device-services.md` §4.2 vs `rep/rep4_draw.h` | data structs hold no pointer / `rep_draw_frame_t.pixels` | VERIFIED |
| `docs/app-abi.md`, ABI 1-3 text elsewhere | describes removed code | VERIFIED |
| `storage-io.md`, `m9-stabilization.md` | stale task priorities and executor stack size | VERIFIED |
| `internal-heap-audit.md` §5, §9.1, §9.4 | tables predate step 2; "static view not built yet" although it is | VERIFIED |
| `roadmap.md` | 72 h soak text predates the 2026-12-29 waiver in places | INFERENCE |
