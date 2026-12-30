# Findings

Code: `eabi` `52394dd` (CUR), `claude/network-n1` `d2c4f73` (N1). No board run by this audit.
P0 = brick, data loss or crash in normal use; P1 = wrong behaviour or a blocker for the next services;
P2 = bounded or rare. "S" = structural, "I" = implementation bug.

**No P0 is proven.** Three things could turn out to be one and are untested: the unexplained LVGL crash
(K3), a restart issued during a Flash erase (R2 below), and the lock-out after a failed OTA activation (R1).
An independent review ([evidence/critic.md](evidence/critic.md)) upheld the P1 list with the corrections noted here.

Details and interleavings: [lifecycle-concurrency](evidence/lifecycle-concurrency.md) (F..),
[network](evidence/network.md) (ARCH.., N-..), [memory](evidence/memory.md), [ABI and tests](evidence/abi-tests.md).

## P1

| ID | Finding | Kind | Where | Label |
|---|---|---|---|---|
| R1 | A failed OTA activation leaves `ACTIVATION_PENDING` with an error: menu restart, `RO1 RESTART`, `RS1 REBOOT`, sleep and apps all refuse. Only a hardware reset or power loss ends it (documented lock, but nothing can leave it) | I | `roundie_ota/ota.c` `roundie_ota_activate`, `power_manager.c` `ota_idle`, `ota_diagnostics.c`, `recovery_diagnostics.c` near 150-160 | VERIFIED (code re-read) |
| R2 | Under XIP from PSRAM, `esp_restart()` can run while another task erases Flash; restart callers ignore the writer-park result. A busy chip at reset could end in a watchdog reset that latches Safe Mode | S | `power_manager.c:127`, IDF `spi_flash_os_func_app.c` | HYPOTHESIS (needs a restart-under-write test) |
| F3 | Microphone switch and alarms are written only at the 5 s sample; no restart path flushes. Microphone off, restart within 5 s, boots **on**. A failed NVS write is not retried | I | `main/main.c` `deadline_persist`, `microphone_persist`, sample gate near 1048 | VERIFIED (code re-read) |
| F4 | A quarantined app unload blocks menu Restart, Safe Mode, storage mode, sleep and OTA without limit; only USB `RS1 REQUEST` (forces Safe Mode after 3 s) or power loss gets out. The one production hold is an LVGL frame copy, so the trigger is narrow | S | `power_manager.c` `restart()`, `roundie_elf/manager.c` `acknowledged()` | VERIFIED path, frequency PENDING |
| ARCH-02 | (N1) sleep can be entered while the Wi-Fi driver is initialising; RF starts before resume | S | `roundie_network/idf/service.c` `radio_start`, `suspend` | VERIFIED, host reproduction |
| ARCH-03 | (N1) failed `esp_wifi_deinit` marks the radio off with a live driver, no recovery until restart; sleep continues after a stop timeout | I + S | `service.c` `radio_stop`, `power_manager.c` | VERIFIED |
| ARCH-05 | (N1) GOT_IP and DISCONNECTED delivered together: ONLINE with no link, no reconnect. Existing test passes | I (event model S) | `roundie_network/policy.c` | VERIFIED, host reproduction |
| ARCH-06 | (N1) connect can take about 75 s; HTTP allows 15-30 s for everything; a short-deadline caller never reaches the second network | S | `policy.c`, `device-services.md` §12.14 | VERIFIED, host reproduction |
| T1 | Acceptance checks that cannot fail: `events_dropped` forced 0, several budget counters never written; endurance "no drop/rejection" is vacuous | I | `roundie_elf/manager.c` near 321-333 | VERIFIED |
| T2 | Unload memory is checked only by REP4 `diag`, on global heap: false FAIL with radio toggling, false PASS for small leaks | S | `run_rep4_diag.py` | VERIFIED |
| A1 | Limits an app cannot know: 8 subscription slots for 8 users, one pool of 32 shared by operations, timers and subscriptions | S (ABI) | `rep4_core.h`, `rep4_core.c` | VERIFIED |
| M1 | (N1) `sdkconfig.rep.defaults` says it is the HTTPS-measured configuration but lacks `MBEDTLS_EXTERNAL_MEM_ALLOC` and `DYNAMIC_BUFFER`; the 96,140 B figure does not transfer. No TLS user exists in N1 yet, so it blocks HTTP rather than being a defect today | I | N1 `sdkconfig.rep.defaults` | VERIFIED (built sdkconfig: internal allocation), INFERENCE (effect) |
| M2 | The 64 KiB floor is proven only for spike code; not for N1, audio with TLS, OTA, USB storage, 1.75C, `legacy` profile | evidence gap | | PENDING |

## P2

| ID | Finding | Kind |
|---|---|---|
| ARCH-07 | Spec gap (narrower than first stated): §12.14.8 exempts detached POST, but whether unload waits for the radio that a detached POST still holds is unspecified | S |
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

## Added by the second reading pass (all P2)

| ID | Finding | Kind |
|---|---|---|
| F24 | First BOOT press after a touch wake is ignored (host reproduction) | I |
| F25-F26 | App UI view may never be retired after a long GUI stall; a refused destroy is ignored | S / I |
| F27, F31 | Learned battery capacity and watch face choice can be lost on one write error (same class as F3) | I |
| F28 | Safe Mode during a frame copy leaks a hold, which quarantines the app (then F4) | S |
| F29 | An alarm panel can cover the runtime Safe Mode screen | I |
| F30 | Watch face gallery can show a late preview under another name | I |
| F32 | One speaker start failure means no sound, alarms included, until reboot | I |
| G1 | `time->now` / `deadline.read` zero-fill up to the app's `struct_size` without a range check (panic) | I |
| G2 | Oldest fired alarm compares microseconds with UTC seconds | I |
| B1 | Screen off and on during OTA can leave a blank panel without the update view (device test) | S, INFERENCE |
| B2-B6 | Hidden face element tappable; Inbox cap counts junk entries; install consent has no file identity; gauge CFGUPDATE never recovered; dangling mic handle (latent) | I / S |

Sources: [lifecycle-concurrency](evidence/lifecycle-concurrency.md) §6, [gap-elf](evidence/gap-elf.md),
[gap-board](evidence/gap-board.md) (B1-B6 are its F1-F6).

## Sequences for ARCH-02, ARCH-04, ARCH-05 (N1 `d2c4f73`)

**ARCH-02, sleep during radio start** (VERIFIED; host run `repro/service_harness.c`):
1. Network worker: `radio_start()` calls `netif_setup()` and `driver_init()` (`roundie_network/idf/service.c:201-209`); `radio_on` is still false.
2. system_worker: `roundie_network_suspend()` blocks SLEEP and loops on `radio_on` only (`service.c:444-457`), returns true at once.
3. `main/power_manager.c:422-426` calls `light_sleep()`.
4. Worker: `radio_on = true` (`service.c:211`), then `esp_wifi_start()` and connect (`service.c:216-222`) with no blocker recheck.

**ARCH-04, OTA without the radio stopped** (VERIFIED by reading, not run):
1. system_worker: `main/ota_diagnostics.c:212` `roundie_ota_execute()` runs `esp_ota_begin()` (`components/roundie_ota/ota.c:224`); phase RECEIVING is set only afterwards (`ota.c:233`).
2. `ota_diagnostics.c:219` publishes; the GUI loop, on its next pass, calls `roundie_network_block(UPDATE)` (N1 `main/main.c:2330-2335`).
3. Nobody waits for the radio. READY (up to 300 s) is not in the blocked set.

**ARCH-05, coalesced events** (VERIFIED on host: `docs/architecture/evidence/repro/run.sh <N1 tree>`, case B):
`GOT_IP|DISCONNECTED` in one step gives ONLINE, `wait=UINT32_MAX`, no reconnect; two steps reconnect.
`roundie_network/policy.c:64-68` tests GOT_IP and returns before DISCONNECTED.

## Known stability issues (no common cause found; non-reproduction is not a fix)

| ID | Issue | State |
|---|---|---|
| K1 | QMI8658 gyro words 0x8000 (`gyro-rest`) | PENDING; counted, not recovered, not masked |
| K2 | Audio `end-unexpected` (1 of 193), I2C timeout in the 10 min campaign | PENDING; F11/F12 are hypotheses |
| K3 | LVGL `LoadProhibited` after about 66 h on 0.3.174 | unexplained; no test covers it since the soak waiver. A `coredump` partition exists but `rep` sets core dump to none |
| K4 | Earlier TWDT in `qmi8658_stop` | root cause was the stack monitor livelock, fixed |
