# Resource model

Full inventory, scenario matrix and thresholds: [evidence/memory.md](evidence/memory.md). This page holds
the rules and the budget.

## 1. Lifetime classes and policy (proposed)

| Class | Rule | Examples |
|---|---|---|
| SYSTEM | allocated at boot, never freed, static where possible | stacks of permanent workers, LCD DMA buffers, speaker DMA kept for alarms |
| LAZY_PERMANENT | ESP-IDF cannot free it: allocate **once at one fixed point of boot** when the feature is usable in this boot, never "on first use somewhere" | netif, event loop, driver one-time locks |
| SERVICE | held while the service has a user; release is confirmed before anyone relies on it | Wi-Fi driver, microphone task and DMA |
| INSTANCE | PSRAM, quota, freed at unload | app image, heap, frames |
| OPERATION | freed with the operation, even if detached | rings, job copies |
| TRANSIENT | one step only | ELF input buffer |

No new allocator and no resource manager. A large buffer never falls back to internal RAM silently.

## 2. Measured position (quoted, not re-measured)

| Scenario | `boot_min` internal | Over the 65,536 B floor |
|---|---|---|
| Idle, step 2 | 171,532 | +105,996 |
| Wi-Fi scan + full REP4 (spike) | 102,660 | +37,124 |
| Wi-Fi + HTTPS + full REP4 (spike, before audio on demand) | **96,140** | **+30,604** (worst measured) |
| Audio on demand | +14,324 free at idle | not measured together with Wi-Fi |

Free PSRAM about 7 MB; lowest seen with Wi-Fi about 6.1 MB.

Not measured: N1 itself, a real hotspot, TLS with recording or alarm, OTA, USB storage, sleep with
radio, 1.75C, `legacy` profile. 1.75C display buffers are about 29 KiB larger (INFERENCE from
`main.c`), which would leave about 1.6 KB of margin in the worst measured case.

Static cost of the network code alone, radio never started: +17,608 B internal (VERIFIED, cloud build,
[evidence/build-sizes.md](evidence/build-sizes.md)). It is inside every N1 scenario and is not in the eabi idle figure.

## 3. Coexistence (proposal; product decisions marked *)

| Combination | Rule |
|---|---|
| USB storage with applications or network | exclusive (already so) |
| Light sleep with any active audio, radio or app callback | not allowed: stop first, abort the sleep if a stop is not confirmed * |
| OTA with radio | radio off before `esp_ota_begin` |
| App + Wi-Fi + HTTPS | allowed, must meet the floor |
| Playback + recording | allowed at one sample rate (already so) |
| Alarm | preempts application audio and system tones; never refused |
| MP3 network streaming | not budgeted; needs a spike before it is promised (HYPOTHESIS: about 18-22 KB margin if decoder state is PSRAM) |

## 4. Budget rule (proposed)

1. Floor unchanged: `boot_min >= 65536`.
2. Each service states its internal, PSRAM, DMA and stack cost per state (off, activating, peak, after).
3. The listed required combinations are measured on the final image and reported with `phase_min`,
   largest block and DMA-capable free beside `boot_min`.
4. A new service is accepted only if the worst required combination still meets the floor.
5. The proposed reserve of about 124 KB is **not** adopted as a gate: it is met nowhere and rests on
   one subsystem's size. Keep it as information.

## 5. Thresholds

| Value | Assessment |
|---|---|
| 65,536 floor | keep; add an automatic check in the hardware runner |
| 49,152 ELF admission | no measured basis; replace with a value derived from measured launch need. **Owner approval needed** |
| 16 KiB / 8 KiB OTA self-test | a liveness check, not the floor; keep and say so |
| App quotas (heap 4 KiB, code/data 16 KiB) | PSRAM now; the limit is a product choice, not a memory necessity |
