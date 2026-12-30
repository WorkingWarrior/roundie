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

## 4. Test criteria: proposed changes, **owner approval required, none applied**

| Criterion today | Why inadequate | Proposed | Effect on detection |
|---|---|---|---|
| REP4 `memory stable across cycles` (global heap, 2,048 B) | fails when the radio toggles; passes leaks under about 227 B per cycle | per-owner counts must be zero after quiescence; keep global heap as a trend over 20 or more cycles in a recorded state | stricter and attributable |
| "no drop or rejection" | counters never written | count real refusals (`LIMIT`, `BUSY`, unload blocked) | restores an empty check |
| `boot_min >= 65536` | per-region lows from different moments; reads about 32 KiB low (not yet shown on a board) | **keep**; also report `phase_min` and largest block per scenario | no weakening |
| mean frame period 1.10x | may be distorted by the 10 ms tick (HYPOTHESIS) | measure first; no change proposed now | none |

Details and the remaining criteria: [evidence/abi-tests.md](evidence/abi-tests.md) §4.

## 5. Board measurements still missing before stage 5

Face, app peak and sleep on current `eabi` (idle, record, play+record and REP4 were measured 2026-12-30); N1 with a real network; TLS with audio and alarm;
OTA and USB storage minima; `heap_caps_print_heap_info` at `app_main`. 1.75C stays unvalidated.
