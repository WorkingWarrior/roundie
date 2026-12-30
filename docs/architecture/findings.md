# Findings

Code: `eabi` `52394dd` (CUR), `claude/network-n1` `d2c4f73` (N1). No board run by this audit.
P0 = brick, data loss or crash in normal use; P1 = wrong behaviour or a blocker for the next services;
P2 = bounded or rare. "S" = structural, "I" = implementation bug.

**No P0 is proven.** One crash is still unexplained (K3) and could turn out to be one.

Details and interleavings: [lifecycle-concurrency](evidence/lifecycle-concurrency.md) (F..),
[network](evidence/network.md) (ARCH.., N-..), [memory](evidence/memory.md), [ABI and tests](evidence/abi-tests.md).

## P1

| ID | Finding | Kind | Where | Label |
|---|---|---|---|---|
| F3 | Microphone switch and alarms are written only at the 5 s sample; no restart path flushes. Microphone off, restart within 5 s, boots **on**. A failed NVS write is not retried | I | `main/main.c` `deadline_persist`, `microphone_persist`, sample gate near 1048 | VERIFIED (code re-read) |
| F4 | A quarantined app unload blocks menu Restart, Safe Mode, storage mode, sleep and OTA without limit; only a USB command forces out | S | `power_manager.c` `restart()`, `roundie_elf/manager.c` `acknowledged()` | VERIFIED path, frequency PENDING |
| ARCH-02 | (N1) sleep can be entered while the Wi-Fi driver is initialising; RF starts before resume | S | `roundie_network/idf/service.c` `radio_start`, `suspend` | VERIFIED, host reproduction |
| ARCH-03 | (N1) failed `esp_wifi_deinit` marks the radio off with a live driver, no recovery until restart; sleep continues after a stop timeout | I + S | `service.c` `radio_stop`, `power_manager.c` | VERIFIED |
| ARCH-05 | (N1) GOT_IP and DISCONNECTED delivered together: ONLINE with no link, no reconnect. Existing test passes | I (event model S) | `roundie_network/policy.c` | VERIFIED, host reproduction |
| ARCH-06 | (N1) connect can take about 75 s; HTTP allows 15-30 s for everything; a short-deadline caller never reaches the second network | S | `policy.c`, `device-services.md` §12.14 | VERIFIED, host reproduction |
| ARCH-07 | Spec: detached operations, instance end, radio release and the memory test contradict each other | S | §8.4, §12.14.8-9 | VERIFIED |
| T1 | Acceptance checks that cannot fail: `events_dropped` forced 0, several budget counters never written; endurance "no drop/rejection" is vacuous | I | `roundie_elf/manager.c` near 321-333 | VERIFIED |
| T2 | Unload memory is checked only by REP4 `diag`, on global heap: false FAIL with radio toggling, false PASS for small leaks | S | `run_rep4_diag.py` | VERIFIED |
| A1 | Limits an app cannot know: 8 subscription slots for 8 users, one pool of 32 shared by operations, timers and subscriptions | S (ABI) | `rep4_core.h`, `rep4_core.c` | VERIFIED |
| M1 | (N1) `sdkconfig.rep.defaults` says it is the HTTPS-measured configuration but lacks `MBEDTLS_EXTERNAL_MEM_ALLOC` and `DYNAMIC_BUFFER`; the 96,140 B figure may not transfer | I | N1 `sdkconfig.rep.defaults` | VERIFIED (options), INFERENCE (effect) |
| M2 | The 64 KiB floor is proven only for spike code; not for N1, audio with TLS, OTA, USB storage, 1.75C, `legacy` profile | evidence gap | | PENDING |

## P2

| ID | Finding | Kind |
|---|---|---|
| ARCH-01 | Wi-Fi init policy changed three times; the last version's gain is unmeasured | S |
| ARCH-04 | No guarantee the radio stops before OTA; the block is relayed by the GUI loop; READY is unblocked. P1 once requests are common | S |
| ARCH-08 | (N1) retry of `netif_setup()` after a partial failure asserts. Audio capture rollback is sound | I |
| F1 | After wake, GUI and io_worker are released only after an RTC wait of up to about 1.2 s | I |
| F2 | A screen-on request is dropped during sleep phases | I |
| F5-F7 | Check-then-act before sleep/restart; stale "parked"; work waits for a 5 s heartbeat | S / I / S |
| F8-F9 | `SLEEP_PARK` has no timeout; overlapping requests; Safe Mode latch not rolled back | I |
| F10 | Launcher stuck in ERROR (development path), host reproduction | I |
| F11-F12 | I2C bus lock without priority inheritance; one codec-open error ends the audio session | S (possible cause, not proven) |
| F13-F15 | Audio stop/mic-off can fail silently; owner check gaps; capture not in sleep admission; a second alarm tone is dropped | I / S |
| F16-F19, F23 | Needless io_worker wakes; unlocked OTA status copy; lost USB import request; input deaf before sleep; deadline timer ordering | I |
| N-1..N-6 | (N1) Safe Mode does not stop the radio; reason-8 refusal costs 15 s; LOST_IP unhandled; list edit drops the link; one driver error fails the attempt; FAILED never retried | I |
| M3 | ELF admission needs 49,152 B internal free; a launch uses about 0; below the floor and unmeasured | S |
| M4 | The floor is checked by hand only; OTA self-test confirms with 16 KiB free | S |
| M5 | Storage job copies (up to 16 KiB) use plain `malloc`, internal and outside quotas | I (INFERENCE) |
| M6 | `boot_min` reads about 32 KiB low (source analysis); free-heap figures include non-DMA RAM | measurement, PENDING on board |
| A2-A5 | Pointer in a data struct; service majors cannot be registered; revocation specified but unused; stale host tools reject valid status | I |

## Known stability issues (no common cause found; non-reproduction is not a fix)

| ID | Issue | State |
|---|---|---|
| K1 | QMI8658 gyro words 0x8000 (`gyro-rest`) | PENDING; counted, not recovered, not masked |
| K2 | Audio `end-unexpected` (1 of 193), I2C timeout in the 10 min campaign | PENDING; F11/F12 are hypotheses |
| K3 | LVGL `LoadProhibited` after about 66 h on 0.3.174 | unexplained; no test covers it since the soak waiver. A `coredump` partition exists but `rep` sets core dump to none |
| K4 | Earlier TWDT in `qmi8658_stop` | root cause was the stack monitor livelock, fixed |
