# Adversarial review of the Roundie architecture decision

Static review of `eabi` (082ee3c, code = 52394dd), `roundie-n1` (d2c4f73), ESP-IDF tree. Nothing was built or run on a board.
Marks: [F] read in code/config/docs, [I] inferred, needs a test. `n1:` = /home/user/roundie-n1. `svc` = n1:components/roundie_network/idf/service.c.

## Verdict

Direction is right, but variant B as described would not work. A flat "BLOCK all, QUIESCE all" table deadlocks on real
dependencies (3.1), and "user restart is forced" is unsafe without a flash-idle rule and a Safe Mode rule (3.4).
B also does not address the owner's complaint: the back-and-forth is about memory measurements, yet the memory budget is step 7.
Adopt B' (section 5): extend the existing sleep state machine into ordered steps, and move budget/config/test criteria to the front.

## 1. Defect claims

| # | Verdict | Evidence |
|---|---|---|
| no P0 | WEAKENED | No proven P0 found. Two candidates must be tested before saying "none": 3.4 (reset during a flash erase), 4.1 (no software exit after a failed OTA activation) |
| a | UPHELD, wider | The toggle wakes the worker (main/main.c:296-297), but persistence is behind the 5 s gate (`continue` at 1048-1050, calls at 1065-1066). No restart path flushes. Also: `dirty` is cleared BEFORE the write (221, 304), so a failed NVS write is never retried. The mic default is ON (281, 325): a lost "off" returns as consent |
| b | WEAKENED | See 1.1 |
| c | UPHELD, understated | `radio_on` is set only after `driver_init()` (svc `radio_start`), so `roundie_network_suspend` can return true during init. Worse: on its 2 s timeout the code only logs "Sleeping with the radio still stopping" and sleeps anyway (n1:main/power_manager.c, before `light_sleep`) |
| d | UPHELD, worse | `radio_stop` clears `radio_on` after any deinit error. IDF keeps `s_wifi_inited`, so the next `esp_wifi_init` returns INVALID_STATE (esp-idf/components/esp_wifi/src/wifi_init.c:372-377) and `radio_stop` then skips deinit. No Wi-Fi until reboot, and suspend reports "quiet" with a live driver |
| e | UPHELD | n1:components/roundie_network/policy.c tests GOT_IP first and returns; DISCONNECTED in the same mask is lost, then wait = UINT32_MAX. Stays ONLINE while wanted. No test passes both bits (n1:tests/test_network.c) |
| f | UPHELD | 4 networks x 15 s; the "15 s elapsed" test is made only at the end of a pass. A first pass of quick failures ending just under 15 s starts another 60 s pass: about 75 s. One silent network: 15 s; all four silent: 60 s |
| g | WEAKENED | §8.3 rules storage writes; §12.14.8 explicitly exempts POST ("also a detached POST" is aborted). That is a stated exception. The real gap: §12.14.9 (N1) says http releases the radio when the instance stops, but a detached POST keeps it. Unspecified: whether unload/park waits for it. One sentence of spec, not P1 |
| h | UPHELD | tools/hardware_validation/run_rep4_diag.py:317, 398, 466, 509, 546, 638 record a literal `True`. These are harmless install markers (install raises on failure), but they inflate "64/64" |
| i | UPHELD | `rep_limits_t` (include/rep/rep4.h:148-161) has no subscription count; the core has 8 slots (rep4_core.h:100). Operations and STATE records share 32 (rep4_events.h:19); ops slots also hold DETACHED ops of earlier instances (rep4_core.h:120), so `max_operations` is not a guarantee. `reserved[2]` can carry the fix. P2 now, P1 before the ABI freeze |
| j | UPHELD as fact, wrong priority | Resolved N1 config: MBEDTLS_INTERNAL_MEM_ALLOC=y AND MBEDTLS_DYNAMIC_BUFFER unset (bld-n1/.../sdkconfig:3148, 3162). N1 makes no TLS connection, so no defect today; it is a blocker for HTTP. The comment in n1:sdkconfig.rep.defaults ("the configuration measured with HTTPS") is false: the N0 spike had mbedTLS heap in PSRAM and dynamic buffers (docs/n0-wifi-memory.md:137-138) |

### 1.1 Quarantine
- "Forever" is right for menu restart, menu Safe Mode, storage mode, sleep and OTA: all test `runtime_busy()` (power_manager.c:104-109, 167, 97;
  ota_diagnostics.c:175, 140-145) and `roundie_elf_busy()` is true in UNLOAD_BLOCKED (manager.c:172-177).
- REFUTED for USB Safe Mode: `RS1 REQUEST` has a 3 s deadline and then restarts anyway, latch sealed in RTC RAM (recovery_diagnostics.c:179-194, 504-506).
- Production trigger is narrow: the only non-diagnostic hold is one LVGL frame copy (draw4.c:103, 131). It sticks only if the GUI stops
  (its watchdog resets) or the async copy completion is lost (render.c, `view_copying` returns forever). No field occurrence is recorded.
- Correct wording: "a lost frame-copy completion locks out all on-device transitions; only USB or power loss recovers". P1 for impact, low likelihood.

## 2. Structural claim

- ELF core, handles, holds, single executor: UPHELD by reading (hold admission/release manager.c:822-850; memory never freed on timeout 1192-1243).
- LVGL in one task: UPHELD. But the GUI task also calls `esp_restart()` itself in 7 places (main.c:1262, 1279, 1396, 1609, 2234, 2327;
  storage_mode_screen.c:377). "One restart function" must allow for this (3.3).
- Worker model sound: WEAKENED. `system_worker` runs USB RX, OTA flash writes, NVS, RTC/gauge I2C, power, recovery and the watchdog. By the
  code's own comment gauge restore blocks it for up to about 7 s (main.c:1114-1141). It is the least predictable task, and B makes it the coordinator.
- No common stop mechanism: UPHELD, with a caveat: one exists for sleep (REQUESTED, PARK, PARKED, RESUMED in power_manager.c:328-415 and
  power_gui.c:355-417) and is bypassed by the others. So the problem is "not reused", not "missing".
- No rule for permanent allocations: WEAKENED. docs/internal-heap-audit.md §9 has a lifetime table and §9.3 a proposed reserve, awaiting the
  owner. Missing is a decision and enforcement.
- Budget/tests on global heap: UPHELD. run_rep4_diag.py:322-324 compares global free across cycles; it fails with Wi-Fi on (63/64).
  Worse: the OTA self-test confirms an image with 16,384 B internal free (main.c:2301-2303), a quarter of the 64 KiB requirement.

## 3. Variant B

### 3.1 Flat participants deadlock (blocker) [F]
- App unload is driven by io_worker: `roundie_launcher_poll` and `roundie_app_runtime_poll` run there (io_worker.c:236-238; the UNLOAD request is
  in launcher.c:440-460). Quiet io_worker before the app has gone: the app never unloads.
- The executor waits for the GUI to finish UI transitions (main.c:354-371; bridge.c `roundie_ui_transition`); the launcher needs `ui.outstanding == 0`.
  Quiet the GUI before the app: same result.
- Detached storage writes run in io_worker after the unload (storage4.c `roundie_elf_storage4_poll`) and count as busy.
- Required order: app -> audio, network -> detached storage drained -> GUI -> io_worker -> own NVS flush. Restore in reverse.
  "Block" of io_worker must mean "no new packages/uploads", not "stop polling". A table without order or phase cannot express this.

### 3.2 Blocking in system_worker
- Watchdog 10 s, panic on (sdkconfig.defaults:22-25). Synchronous waits today: io park 250 ms, network 2 s, RTC edge about 1.2 s before sleep.
  App 3 s + network 2 s + audio + GUI as blocking calls also stops USB. `quiet()` must be a poll returning at once, one step per pass.
- The coordinator is itself a participant (NVS flush, OTA session, gauge restore) and cannot ACK to itself: make these inline steps.
  A power request during gauge restore waits up to 7 s; make gauge restore stepwise or refuse/abort it on a transition.
- Benefit to keep: OTA writes and NVS commits of this same task can never overlap its own restart.

### 3.3 Transitions that do not fit block/quiet/unblock
- OTA: a lease lasting minutes (READY lives 300 s, ota.c READY_TIMEOUT_US), GUI and USB must stay alive, ends by abort, timeout or restart.
  It is BLOCK plus a hold, not a transition with COMMIT. It also has a retryable IO_STEP answer (ota_diagnostics.c:190).
- Emergency restarts from the GUI: LCD timeout cannot return, since LVGL would reuse a buffer DMA may own (main.c:1257-1263). A coordinator that
  waits for the GUI's ACK never gets it. Keep a separate `system_restart_fault(site)`: no flush, no waiting, not "planned".
- Rollback: `esp_ota_mark_app_invalid_rollback_and_reboot()` restarts inside IDF (ota.c `roundie_ota_rollback`), bypassing `system_restart(reason)`.
- Leaving storage mode is decided in the GUI (storage_mode_screen.c:366-377) and restarts with no io_worker park and no FAT take-back.
- Sleep has post-commit work (RTC drift correction, home relaunch), and needs cancel on a user wake, not only on timeout.
- In N1 the OTA block is set by the GUI after RECEIVING starts, with no acknowledgement (n1:main/main.c, `roundie_network_block`).

### 3.4 Is a forced restart safe?
- File/NVS level: yes. storage4 writes temp, fsync, rename (storage4.c `run_write`); LittleFS, NVS and otadata tolerate a cut between operations;
  a partial OTA image stays in the inactive slot.
- Flash chip level: NOT shown safe. The build runs XIP from PSRAM (bld-eabi 1.85B rep sdkconfig:1921-1925). There, with no mapped flash page left, IDF erases/programs with
  cache and scheduler running (esp-idf/components/spi_flash/spi_flash_os_func_app.c, `spi1_start`, OP_TYPE_MMAP_LOCK), so another task can call
  `esp_restart()` mid-erase. `esp_restart_noos` (esp32s3/system_internal.c:75-175) does not wait for the chip to be idle.
  [I] ROM may read a busy chip, and the 1 s RTC watchdog it arms may reset again. That reset is WATCHDOG class, which BootGuard treats as
  abnormal even with `planned` set (boot_guard.c:101-102); from STABLE it latches Safe Mode, and a storage-mode request is lost (main.c:1895-1896).
- Exposure exists today: all restart callers ignore the result of `roundie_io_worker_park` (power_manager.c:127, 182; recovery_diagnostics.c:173, 190;
  ota_diagnostics.c:253), and GUI restarts do not park at all.
- Fix: before any planned restart, park writers; if the park times out, close admission to new writes and
  wait a further bounded sector-erase time before resetting. Test: restart during a continuous LittleFS write loop, 200 times, check reset reason. Minutes, not a soak.
- N1: IDF registers `esp_wifi_stop` as a shutdown handler (wifi_default.c:288). `esp_restart()` then runs it in the caller, possibly the GUI, while the network
  worker may be in init/deinit. [I] If it blocks, the watchdog panics and a user restart ends in Safe Mode. Stop the radio first, or unregister it.
- Force must not cover OTA RECEIVING/VERIFYING without an explicit abort, nor an unconfirmed image (a restart there causes rollback).

## 4. Defects the authors' list lacks

1. **No software exit after a failed activation** [F]. `roundie_ota_activate` sets ACTIVATION_PENDING even on error (ota.c). Then every path refuses: menu needs
   IDLE (power_manager.c:110, 61-66); RO1 RESTART and RS1 REBOOT need `last_error == ESP_OK` (ota_diagnostics.c:156-158, recovery_diagnostics.c:155-157);
   RS1 REQUEST needs IDLE. Also no sleep and no apps. The device has no power-off. docs/ota.md:152 documents the lock, not that nothing can end it.
   Same class as (b), P1; allow a planned restart in this state.
2. **Menu Restart and Safe Mode refuse whenever OTA is not IDLE or the image is not VALID** (power_manager.c:110), including after a successful activation. Safe Mode should not depend on this.
3. **Microphone "off" may not stop a system recording** [F]: `roundie_audio_capture_set_allowed(false)` returns if the mutex wait times out
   (capture.c:359-374) and the capture loop never re-reads the flag. Application sessions are revoked separately first (audio_in4.c:169-177), so only
   system or diagnostic captures are exposed today. P3; matters once a streaming service records.
4. **Sleep ignores capture** [F]: `sleep_refusal` tests playback only (`roundie_audio_busy`, power_manager.c:97). Capture ends asynchronously after unload
   (capture.c `release`), so light sleep can start with I2S/codec teardown in progress. [I] effect on the codec.
5. **OTA self-test memory threshold** 16 KiB vs the 64 KiB requirement (main.c:2301).
6. N1: `esp_wifi_deinit` failure has no recovery (1.d); needs state FAULT with "restart required".

## 5. A better variant: B' (generalise what exists)

- One ordered list in the existing `power_worker_step`, not a generic framework: about 5 fixed steps, each `{request, poll, undo, deadline_ms, on_timeout}`;
  array order is the dependency order. The goal (SLEEP, RESTART, STORAGE, SAFE) selects the last step and the timeout policy (abort or force).
- Existing pieces already match: `park_home/resume_home`, `SLEEP_PARK/PARKED`, `io_worker_park/resume`, `network_suspend/resume`.
- OTA uses only the admission block (the existing storage claim plus the network block), acknowledged before BEGIN succeeds.
- Two exits: `system_restart_planned(goal)` in system_worker only; `system_restart_fault(site)` from any task.
- OFF/STARTING/ON/STOPPING/FAULT only for services with slow hardware (network, capture). Making GUI, app and io_worker carry it duplicates states they have.
- AGENTS.md forbids speculative frameworks; a generic participant registry with `required` flags is close to that line.
- A alone is insufficient: five call sites already differ. Rejecting C is right: it adds a stack and rewrites working state machines.

## 6. Migration order: wrong in four places

1. Budget and test criteria (7) must come first. The circle is visible in one day of history: IRAM move and revert (1d5cefd, 62c6fa2); the interface "on
   first use" (558bb00), then "at boot" (d2c4f73), the latter not run on a board. Each step was judged by a different global figure. With 7 last, steps 4-6 are
   accepted by a test known to fail with Wi-Fi on. Freeze the gate, the allocation lifetime table and per-subsystem accounting in step 0.
2. Step 1 cannot fix quarantine without a forced restart, which is step 2/3. Merge 1 and 2, including the flash-idle rule (3.4) and 4.1.
3. N1 defects c, d, e and the mbedTLS config do not depend on the contract. Fix them on the branch now with host tests; at step 5 only suspend/resume changes.
4. Deadline and detached-POST rules (6) define what the network must implement (5): write them before it.

Proposed: 0 gate + lifetime table + per-owner accounting + baseline; 1 restart/persistence/lockout fixes; 2 ordered steps for sleep, restart, storage, Safe Mode;
3 audio incl. capture; 4 deadline/detached spec; 5 network on it, TLS config re-measured; 6 OTA admission; 7 cleanup.

## 7. 64 KiB budget and "ESP32-S3 is sufficient"

- 96,140 B is a valid pass of `boot_min >= 65,536` for that image, margin 30,604 B. `boot_min` sums per-region minima (heap_caps.c:306-316), so
  it cannot overstate the free memory; it is pessimistic. Good gate, poor for attribution.
- It does not transfer to the product. Spike, not N1; mbedTLS in PSRAM with dynamic buffers, which N1 does not have; a 577 B response; 14 requests, one hotspot.
  The 64 KiB response, POST, redirect, bad certificate and reconnect under load were not run.
- [I, estimate] mbedTLS defaults use a 16 KiB RX record buffer, a 4 KiB TX buffer and handshake data. Internal, that is roughly 25-40 KB against
  30.6 KB of margin: likely FAIL as N1 is configured. Fix the config and re-measure before claiming anything.
- Audio on demand (+14,324 B idle) came later but does not help when audio and network overlap, which is the streaming case. The project's own table lists
  "Alarm or sound during HTTPS, OTA with network" as "unknown, not measured" (docs/internal-heap-audit.md §9.2).
- Largest block was 59,392 B with HTTPS; the ELF loader wants 49,152 B free internal. Fragmentation needs its own limit beside the total.
- CPU/PSRAM bandwidth is the weaker point: moving some code out of IRAM raised mean GUI frame time by 13.7 % (70.4 to 80.0 ms, docs/memory-series.md step 3).
  Streaming adds continuous TLS, decode, ring buffers and Wi-Fi in PSRAM. Nothing measured covers it.
- Verdict: S3 sufficient for short HTTPS GETs: SUPPORTED. For HTTP as specified: PLAUSIBLE, needs one run with the final config. For audio streaming: UNPROVEN.
  A one-hour spike (TLS stream + decode + I2S + GUI animation, recording boot_min, largest block, underruns, frame time) should gate the migration.
