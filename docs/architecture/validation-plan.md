# Validation plan

No soak, no 72 h run. One round of host tests and one short board smoke per stage.

## 1. Host (deterministic)

| Test | Covers |
|---|---|
| ordered-step logic with fake steps: all quiet, one never quiet, abort, restore order | stage 2 |
| failed OTA activation still allows a planned restart | R1 |
| restart during a continuous LittleFS write loop, about 200 times, reset reason checked (board) | R2 |
| settings persistence: restart right after a change; write fails once | F3, F27, F31 |
| network policy event table: both bits, stale attempt events, deadlines | ARCH-05, 06 (start from `evidence/repro/`) |
| network service with fake driver: sleep during init, failed deinit, netif retry | ARCH-02, 03, 08 |
| `time->now` with a huge `struct_size` | G1 |

## 2. Fault injection (development builds)

Participant never quiet; storage write error; codec start failure; `esp_wifi_deinit` failure; OTA BEGIN
while the radio starts; quarantine via existing `RE1 HOLD` then menu restart.

## 3. Board smoke per stage

REP4 once after stages that touch runtime or transitions; otherwise the steps of the touched service.
Sleep steps need the owner's approval each time. Hotspot steps need the owner's phone.
At the end of the migration: REP4 and the 10 minute all-services run.

## 4. Test criteria (owner approved 2026-12-30)

| Criterion | Rule | Proven to detect by |
|---|---|---|
| `boot_min >= 65536` | unchanged; `internal_min` of RS1 HEALTH read with `phase` 0 | unchanged |
| per-phase figures | `RS1 PHASE START`/`END` gives `phase_min`; during a phase `internal_min` and `psram_min` read 0; HEALTH also reports largest block, DMA free and largest, PSRAM | host test (`test_boot_guard`) |
| per owner and lifetime | after stop: SDK bytes 0, outstanding 0, core `leaked` 0, `dropped` 0; `ops` (DETACHED included) back to 0 within 10 s | injected orphan record, orphan slot and oversized completion (`test_rep4_core`, `test_rep4_events`), injected counters and a stuck operation in the runner (`test_run_rep4_diag`) |
| expected refusal vs loss | `rejected` counts this instance's ABI 4 core refusals (timers, subscriptions, operations, heap quota); `dropped` counts lost posts and completions since boot | same |
| global heap across cycles | kept: spread within 2,048 B in comparable states | existing |
| global heap trend | 20 or more cycles after warm-up: median free of the last third more than 192 B under the first third | injected 32 B per cycle and 100 B per 5 cycles leaks; one-time steps and noise pass |

Not covered: service-owned leases and sessions are not in `leaked` (holds are checked through `ack`, widgets
through UI STATUS); service `BUSY`/`LIMIT` results are not counted; leaks under about 15 B per cycle need a
longer series.

`CONFIG_HEAP_TASK_TRACKING` is not used (Interrupt WDT panic, `docs/internal-heap-audit.md` §6).
The frame-time limit is unchanged. Remaining criteria: [evidence/abi-tests.md](evidence/abi-tests.md) §4.

## 5. Board measurements still missing before stage 5

Face, app peak and sleep on current `eabi` (idle, record, play+record and REP4 were measured 2026-12-30); N1 with a real network; TLS with audio and alarm;
OTA and USB storage minima; `heap_caps_print_heap_info` at `app_main`. 1.75C stays unvalidated.
