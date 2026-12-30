# Roundie firmware: system inventory (read-only audit)

Tree: `/home/user/roundie` @ 52394dd (eabi). "N1" = N1 branch `/home/user/roundie-n1` @ d2c4f73.
Labels: V = VERIFIED (file:line), I = INFERENCE, H = HYPOTHESIS, P = PENDING.
Paths are relative to the tree. `R/` = components/roundie_. Default profile discussed: `rep`, board 1.85B.
No build output or `managed_components/` was present, so nothing was checked against a linked image or managed-component sources.

## 1. Components and responsibilities

| Component | Responsibility | Label / evidence |
|---|---|---|
| main (10.8 kLOC of .c) | boot sequence, GUI loop + LVGL flush/scaler glue, system_worker, io_worker, app-runtime policy, power manager (2 halves), USB storage/import, all dev protocols, deadline/mic NVS persistence, motion sampler | V main/CMakeLists.txt:1-4, main/main.c:1840 |
| R/board | board HAL: LCD/SPI, touch, I2C sensors (RTC, gauge, IMU), codec/I2S bring-up, backlight, wake sources, gauge learning logic, P0 diagnostics | V R/board/CMakeLists.txt |
| R/elf | ELF validate/load, ABI 4 core, all ABI 4 services (storage, power, display, motion, input, draw, ui, random, deadline, audio out/in), executor task, stack guard, panic crash record | V R/elf/CMakeLists.txt:1-6 |
| R/app_ui | app widget bridge: command queue, shadow state, transitions; LVGL rendering of app widgets | V R/app_ui/bridge.c:6-60 |
| R/launcher | navigation state machine, package list, app view compositing (GDMA copy), quick settings, edge gestures, alarm overlay, drives watch-face GUI | V R/launcher/launcher.c:9-30, render.c:575,980,1231 |
| R/watchface | face format, built-in fallback, face store on /storage, worker-to-GUI mailbox, gallery | V R/watchface/store.c:31-65,357 |
| R/packages | RPK format, install/remove/launch, resources | V R/packages/manager.c |
| R/storage | LittleFS mount, bounded I/O wrappers, I/O-forward queue logic, claim mutex + owner checks | V R/storage/claim.c:13-167 |
| R/storage_mode | USB storage-mode request (RTC RAM) and session/import policy | V R/storage_mode/storage_mode.c:15 |
| R/ota | OTA slot state machine (no lock of its own) | V R/ota/ota.c:112-389 |
| R/boot_guard | BootGuard, NVS latch, app blocklist, restart diagnostics/history | V R/boot_guard/*.c |
| R/power | pure policy: sleep refusal, inhibitors, lifecycle model | V R/power/CMakeLists.txt (no REQUIRES) |
| R/time | wall clock, zone, retention, RT1 parser, IDF port | V R/time/CMakeLists.txt |
| R/audio | speaker task, streams, tones; microphone capture task; rate arbitration | V R/audio/audio.c:473-495, capture.c:296-306 |
| R/platform | header-only seam: time, spinlock, thread id | V R/platform/include/roundie_platform.h |
| R/fonts | generated fonts | V |
| R/network (N1) | on-demand Wi-Fi STA, credentials in NVS, connect policy | V(N1) R/network/idf/service.c |

## 2. Dependency graph

### 2.1 Declared (CMake REQUIRES + PRIV_REQUIRES, project components only). V: each component's CMakeLists.txt

| From | To |
|---|---|
| main | board, fonts, platform, time, storage, ota, boot_guard, elf, app_ui, packages, launcher, watchface, power, storage_mode, audio (+ network N1) |
| elf | app_ui, storage, audio, platform |
| launcher | packages, elf, app_ui, platform, watchface |
| watchface | elf, fonts, platform, storage |
| packages | elf, storage |
| app_ui | fonts, platform |
| audio | board |
| time | board, elf, platform |
| storage | platform |
| board, boot_guard, ota, power, storage_mode, network(N1) | none |

The declared graph is acyclic (I, by inspection of the table).

### 2.2 Real dependencies that differ from the declared graph

| Edge | Mechanism | Label / evidence |
|---|---|---|
| **packages -> main** (cycle main <-> packages) | link-time upcalls declared in `packages/platform.h`, implemented in main: allowed, runtime_busy, clock, allocate, free, capacity, blocked, unblock, execute | V R/packages/manager.c:39,170,185,221,270,533,558,574; main/app_runtime.c:131-229 |
| board -> elf (no REQUIRES) | diagnostic builds only: weak externs and private include path into R/elf | V R/board/i2c_twdt_dump.c:27-29, p0_guard_probe.c:21,48, R/board/CMakeLists.txt |
| time -> elf | type only: `local_time.h` includes `roundie_elf.h` for the app clock struct | V R/time/include/local_time.h:5 |
| launcher public header -> packages | `roundie_launcher.h` includes `roundie_packages.h` but CMake lists packages as PRIV | V R/launcher/include/roundie_launcher.h:2, CMakeLists.txt |
| launcher -> watchface GUI | launcher's GUI pump drives the watch-face GUI | V R/launcher/render.c:1033,1231 |
| elf -> board | none; board-specific services are configured by main | V main/main.c:1964-1997 |
| elf -> packages (runtime only) | resource reader function pointer | V main/main.c:1994 |
| IDF panic handler -> elf | linker `--wrap=esp_panic_handler` | V R/elf/CMakeLists.txt:7, idf/crash_target.c:85 |
| LittleFS managed source | patched copy replaces one TU at configure time | V CMakeLists.txt (tools/patch_littlefs.py block) |

### 2.3 Runtime callbacks registered by main or a peer (inverted control)

| Setter | Registered by | Callee / context | Evidence (V) |
|---|---|---|---|
| roundie_ui_set_gui_wake, roundie_gui_set_wake, roundie_ota_set_gui_wake, roundie_launcher_set_gui_wake, watchface_set_gui_wake, elf_power4/draw4_set_gui_wake, roundie_power_set_gui_wake | app_main | give gui_wake_semaphore | main.c:2183-2203 |
| launcher_set_gui_wake_from_isr | app_main | GDMA copy-done ISR | main.c:2189; render.c:480-487 |
| board_set_input_wake | app_main | touch/BOOT GPIO ISR | main.c:2196; board.c:166-180 |
| board_display_set_draw_done | app_main | SPI done ISR -> task notify GUI | main.c:2026-2028 |
| ui_set_transition_wait | app_main | executor blocks, GUI releases | main.c:2186; bridge.c:308,557 |
| elf_set_worker_wake, launcher_set_wake, watchface_set_wake, io_set_chunk_hook, io_set_access_guard | io_worker_start | notify io_worker / park point | io_worker.c:303-313 |
| power_set_worker_wake | system_worker | eventfd write | main.c:887 |
| audio_capture_set_hook | microphone_load | gui_wake | main.c:335 |
| elf_deadline4_configure(port) | deadline_start | clock/timer/alert/persist functions in main | main.c:271-273 |
| elf_motion4_configure(.demand_changed) | motion4_start | notify motion task | main.c:601-609 |
| power4/display4/input4/ui4/draw4/random4 configure | app_main | service registration (`elf_service_add`, closed once core boots) | main.c:1978-1997; manager.c:930 |
| launcher quick settings / microphone (+ network N1) | app_main | GUI callbacks into main | main.c:2147-2153 |
| storage4_bind, deadline4_bind, draw4_bind_resources | app_runtime / packages | per-instance context | app_runtime.c:221-222; packages/manager.c:570-576 |

## 3. FreeRTOS tasks

Stacks are internal RAM unless stated (I: plain xTaskCreate*). "No affinity" = unpinned. HWM = lowest free bytes recorded in docs; most values predate current code.

### 3.1 Product tasks

| Task | Created by | Prio | Core | Stack (B) | HWM in docs | Label |
|---|---|---|---|---|---|---|
| main = GUI | IDF; `app_main` becomes the GUI loop | 1 during boot, then 3 (main.c:2166) | 0 (I: IDF default, not overridden) | 8192 (sdkconfig.defaults:7) | 2336 (m9-stabilization.md:28); 2176 (:138); 2208 (power-management-m8-b.md:299) | V |
| system_worker | app_main main.c:1927 | 4 | none | 12288 | 3704/4024 (m9:30); 3688 (m9:138); 4552 (m8-b:299) | V |
| io_worker | roundie_io_worker_start io_worker.c:314 (only APP_RUNTIME) | 1 | none | 12288 | none found (P); reported by RS1 HEALTH (recovery_diagnostics.c:44) | V |
| rep_executor | first app launch; executor_stack.c:152 (static TCB) | 2 | 1 | 65536 PSRAM + 64 KiB guard page; 40960 red zone (executor_stack.c:31-36) | 62208 (m8-b:299). m9:31 still says 12288/10120 (stale) | V |
| motion | main.c:596 (motion4_start) | 4 | 1 (executor core) | 2560 | 1300-1328 used (device-services.md:2018 region; main.c:595) | V |
| audio | roundie_audio_init audio.c:487 | 4 | none | 4096 | 3364 (m9:29) | V |
| audio_in | on first capture session capture.c:306; self-deletes :152 | 4; drops to 1 during codec open (capture.c:171-173) | none | 3072 | none (P) | V |
| network (N1) | kick() service.c; self-deletes when radio off | 2 | none | 4096 | none; only logged at radio-off; N1 doc says not measured on board (device-services.md:2390) | V(N1) |

### 3.2 System / third-party tasks

| Task | Notes | Label |
|---|---|---|
| ipc0/ipc1 | stack 1536 since 2026-12-17; HWM 684/864 (progress.md:360); m9 table (1280) is stale | V doc |
| IDLE0/IDLE1 | 1536; HWM 788/792 (m9:27) | V doc |
| esp_timer | prio ESP_TASK_PRIO_MAX-3 (esp_task.h:46), CPU0 default. RS1 HEALTH reported -1 (not found), m9:33 | V; why not found = P |
| FreeRTOS timer service | no project use of software timers found (grep) | I |
| TinyUSB | USB storage mode only (storage_usb.c:266-267, `TINYUSB_DEFAULT_CONFIG`). Stack 4096, prio 5, **core 1** (the executor/motion core; prio above both). Source: esp_tinyusb 3.0.0 (version pinned in idf_component.yml) downloaded from the component registry, include/tinyusb_default_config.h:72-85,160-165, tinyusb_task.c:142. `msc_async_io` task exists only with CONFIG_TINYUSB_MSC_ASYNC_IO (default n, not set in sdkconfig*defaults) | V (effective sdkconfig: I, none generated) |
| Wi-Fi, tiT (lwIP), sys_evt (N1) | created by IDF when N1 prepares/starts | I(N1) |

### 3.3 Diagnostic-only tasks

| Task | Prio / core / stack | Evidence (V) |
|---|---|---|
| dev_burn (x1-2) | 1-3 / pinned / 2048 | io_worker.c:396 |
| stall_probe x4 (never deleted) | 1 and 20 / both / 2048 | stall_probe.c:15-16,66-68 |
| fsbench_x | param / param / 8192 | storage_bench.c:228,427 |
| mic_test | 2 / none / 4096 | audio_diagnostics.c:226 |
| audio_feed (self-test, in R/audio) | 2 / none / 3072 | audio.c:808 |
| heap_audit | 2 / 0 / 4096 **PSRAM** | heap_audit.c:79 |
| p0_probe, p0_stress | 1 / pinned / 3072 | R/board/p0_guard_probe.c:69, p0_alloca_stress.c:55 |
| trace_sleep, trace_cal | 2 and 1 / 0 | tools/trace/calibrate/.../calibrate.c:99,156 |

## 4. Synchronisation and messaging

### 4.1 Queues, semaphores, mutexes

| Object | Type | Producer -> consumer / protects | Evidence (V) |
|---|---|---|---|
| gui_wake_semaphore | binary | any task/ISR -> GUI | main.c:125,2173 |
| transition_semaphore | binary | GUI -> executor | main.c:357-371 |
| io queue (len 2) | queue | system_worker -> io_worker; full = BUSY | io_worker.c:41,306 |
| resume_signal | binary | parker -> io_worker | io_worker.c:305 |
| executor requests (len 1) | queue | io_worker (submit) -> executor | executor.c:314 |
| executor wake | binary | any poster -> executor | executor.c:317 |
| audio requests (len 1) | queue (overwrite) | any -> audio | audio.c:454-467,486 |
| stream_mutex | mutex | speaker stream | audio.c:485 |
| capture mutex | mutex, 50 ms timeouts | capture session | capture.c:241 |
| storage->mutex | mutex, 100 ms | mount/status object | R/storage/storage.c:47-57 |
| claim mutex | static mutex | io-step vs OTA claim flags only; no VFS under it | R/storage/claim.c:13-90 |
| zone_mutex | static mutex | time zone | R/time/idf/clock_port.c:98 |
| network lock (N1) | static mutex | users/policy/store; not held across radio calls | service.c(N1) |

No event groups, ring buffers, stream buffers or software timers in project code (I: grep).

### 4.2 Spinlocks (all critical sections disable interrupts)

| Lock | Where (V) |
|---|---|
| elf manager `lock` (status, core4, mailbox, holds, log ring) | R/elf/manager.c:54 |
| per-service: deadline, display, input, audio_in, draw, motion, power, audio, ui, storage4 | R/elf/*4.c (e.g. deadline4.c:12, storage4.c:66) |
| app_ui, launcher, watchface store, wall_clock | bridge.c:6, launcher.c:9, store.c:32, wall_clock.c:12 |
| audio status_lock, rate_lock, capture state_lock | audio.c:62,70; capture.c:78 |
| boot_guard lock, diag_lock | boot_guard.c:8, diagnostics.c:9 |
| main: sensors.lock, state.dma_lock, roundie_power_shared.lock, storage_usb queue_lock, storage_import, ota_diagnostics, gui_diagnostics, input_latency, stall_probe | main.c:396,436; power_gui.c:30; storage_usb.c:43 etc. |

### 4.3 Task notifications (one index, meaning is per task)

| Target | Meaning | Evidence (V) |
|---|---|---|
| GUI (main) | **LCD DMA completion only** (hence separate wake semaphore) | main.c:123-125,1222,1353 |
| io_worker | "there is work" | io_worker.c:94,228 |
| motion | demand changed | main.c:489,580 |
| rep_executor | creator handshake only | executor_stack.c:142,161 |
| fsbench waiter | diagnostic | storage_bench.c:410,436 |
| network (N1) | inputs/events changed | service.c(N1) |
| system_worker | not notified: `select()` on USB fd + eventfd | main.c:864-917 |

### 4.4 ISRs and IRAM

| ISR / hook | Handler | IRAM | Label / note |
|---|---|---|---|
| CST816S touch GPIO, BOOT GPIO | touch_interrupt, boot_interrupt -> gui_wake_from_isr | no; service installed with flags 0 | V board.c:166-205, main.c:341. Deferred during cache-off (I) |
| SPI LCD colour done | lcd_chunk_done / lcd_transfer_done | no | V main.c:1213,1333; bus config has no IRAM intr flag (board.c, grep) |
| GDMA async_memcpy done | view_copy_complete -> gui_wake_isr | no | V render.c:480-525 |
| ASSIST_DEBUG SP monitor, level 3, CPU1 | monitor_isr | yes | V executor_stack.c:228,371 |
| CPU1 tick hook | monitor_tick | yes | V executor_stack.c:260,385 |
| panic | __wrap_esp_panic_handler | yes | V crash_target.c:85; CONFIG_ESP_PANIC_HANDLER_IRAM=y |
| guard unmap (not an ISR) | unmap_guard: caches frozen, interrupts off | yes | V executor_stack.c:77 |
| CST9217 touch GPIO, BOOT GPIO (1.75C) | touch_interrupt, boot_interrupt -> input_wake | no; flags 0 | V boards/waveshare_s3_touch_amoled_1_75c/board.c:182-225,260 |
| touch/BOOT hook chain (DEV_ELF) | gui_wake_from_isr -> roundie_input_latency_isr (portMUX) | no (flash code, consistent with non-IRAM service) | V main.c:340-343; input_latency.c (roundie_input_latency_isr) |
| SPI master (LCD bus) interrupt | IDF spi_intr | interrupt **not** IRAM-flagged: boards leave bus intr_flags 0 (handler code is in IRAM, CONFIG_SPI_MASTER_ISR_IN_IRAM default y) | V 1.75C board.c:309-321, spi_master.c:282; 1.85B I (grep) |
| I2C, I2S | IDF drivers | not IRAM: CONFIG_I2C_ISR_IRAM_SAFE / I2S_ISR_IRAM_SAFE default n, not set in project defaults | I (Kconfig default; no generated sdkconfig) |
| USB Serial/JTAG | IDF driver | no: esp_intr_alloc flags 0 | V esp_driver_usb_serial_jtag/src/usb_serial_jtag.c:225 |
| esp_timer (systimer) | timer_alarm_isr | yes: CONFIG_ESP_TIMER_IN_IRAM default y adds ESP_INTR_FLAG_IRAM | V esp_timer_impl_systimer.c:192-204; effective value I |
| GDMA (async_memcpy channel flags), USB OTG DCD (TinyUSB stack), Wi-Fi | driver/binary | not checked (GDMA handler code IRAM by default, alloc flags unchecked; espressif/tinyusb source not fetched) | P |

`CONFIG_SPIRAM_XIP_FROM_PSRAM=y` in rep (sdkconfig.rep.defaults) keeps cache usable during flash writes, so the non-IRAM callbacks are not a flash-write hazard there (I). LVGL hot paths optionally `noflash` (main/lvgl_iram.lf); cold BSS to PSRAM (main/psram_cold.lf, V).

### 4.5 Timers

| Timer | Kind | Purpose | Evidence (V) |
|---|---|---|---|
| deadline | esp_timer one-shot | wake GUI; GUI polls deadline4 and alerts | main.c:154-174,266; render.c:575-579 |
| elf_wait | esp_timer one-shot (task dispatch) | sub-tick executor deadlines | executor.c:298-312,324 |
| hold_timer | esp_timer, diag | RE1 HOLD | elf_diagnostics.c:260 |
| LVGL refresh/indev/anim | lv_timer in GUI | rendering; touch read paused when idle | main.c:2196-2290 |
| task WDT (10 s, panic) | subscribers: GUI, system_worker, io_worker, executor (only around native code) | main.c:1603,2167; main.c:966; io_worker.c:196; executor.c:178-197 |

GUI and executor unsubscribe before long/unbounded waits (V main.c:2376-2388, executor.c WATCH_KEEP_US). motion, audio, audio_in, network are not WDT-subscribed (I: no esp_task_wdt_add there).

### 4.6 "Workers"

| Worker | Loop content | Wake / period |
|---|---|---|
| system_worker (`sensor_worker`, main.c:919-1144) | USB line demux (RT1/RS1/RW1/RG1/RO1/RA1; forwards RP1/RF1/RE1), OTA poll, recovery/BootGuard tick, power manager (incl. light sleep), 5 s sensor sample, NVS writes (deadline, mic, network N1), gauge learning/restore (may block ~7 s, V main.c:1116) | select: 10 ms busy / 1 s / 5 s |
| io_worker (io_worker.c:187-260) | forwarded lines, app runtime poll, packages, watchface, storage import, launcher poll, storage4 jobs, draw4 resources, app logs | notify; 10 ms import / 1 s / 5 s |
| executor | loads and runs the single app | semaphore + esp_timer |

V for all three.

## 5. Shared buses, devices, resources

| Resource | Users (task) | Arbitration | Label |
|---|---|---|---|
| I2C bus (touch, RTC, gauge, IMU, codec control) | GUI (touch), motion (core 1), system_worker (RTC/gauge), audio/audio_in (codec), app_main at boot | only IDF per-transaction `bus_lock_mux` (i2c_master.c:1019); no board-level lock in board.c | V. Multi-transaction gauge/RTC sequences are single-owner by convention (I). Motion read 2.2 ms per 20 ms = 11 % bus (device-services.md, ~:2015) |
| SPI2 QSPI LCD | GUI only (draw, power on/off) | single owner | V main.c:1299,1462; power_gui.c:75-95 |
| LVGL | GUI task only | no lock | I (all call sites found are GUI) |
| I2S + codecs | audio, audio_in | rate_lock arbitration between them | V audio.c:218-260 |
| /storage (LittleFS) | io_worker owner after boot; guest = diag helper | owner check (dev builds abort), claim flags, park protocol (250 ms) | V claim.c, io_worker.c:105-145, storage_bench.c:397 |
| USB PHY | USB Serial/JTAG (system_worker) XOR TinyUSB MSC+CDC (storage mode, chosen at boot) | restart into mode | V main.c:933-950,1895 |
| Serial TX | several tasks write records/logs | driver TX mutex | I (comment main.c:760) |
| NVS | system_worker, boot_guard, time, gauge learning, network(N1) | NVS internal locking | I |
| GPIO ISR service | touch driver and board | install tolerated twice | V board.c:183-190 |

## 6. Significant global state

| State | Owner / accessors | Evidence (V unless noted) |
|---|---|---|
| `sensors` (board ptr, rtc, battery, ready) | written by app_main then system_worker; read by GUI | main.c:427-437,2205 |
| `gui_state_t state` on app_main's stack, referenced by ISRs (reason headless_recovery never returns) | GUI + SPI ISR | main.c:2018, 1833-1837 |
| elf manager `status/snapshot/mailbox/core4/holds`; `status` written by executor partly outside lock, published by state() | manager.c:54-102,163 |
| `services4[]` registry, frozen at core4_boot | manager.c:861-945 |
| launcher `status`, `discovered[]` | launcher.c:9-30 |
| packages `status.phase`, `transfer` without lock; `roundie_packages_busy()` read from system_worker (power/recovery) while io_worker writes | packages/manager.c:24-31,229; race is benign-looking (I) |
| elf_diagnostics `file` likewise (`roundie_elf_transfer_busy`) | elf_diagnostics.c:43 |
| roundie_power_shared | power_shared.h |
| RTC_NOINIT: deadline table, crash record, boot_guard, boot diag, storage mode request, clock retention | main.c:153; crash.c:29; boot_guard.c:19; diagnostics.c:25; storage_mode.c:15; clock_port.c:60 |

## 7. Init, deinit, boot order

`app_main` (main.c:1840-2216), V:

1. heap audit; crash record read; BootGuard begin; boot diag; recovery health hooks; OTA diagnostics
2. nvs_flash_init (no erase); BootGuard persistence; stored crash; boot history; local time; elf firmware version
3. storage-mode one-shot; fault-injection step; storage diagnostics/mount (fail -> Safe Mode)
4. wall clock init; **io_worker**; **system_worker** (from here USB/OTA/recovery live before any board/GUI); headless stop if recovery skips GUI
5. board start (or start_recovery); audio init + audio4, mic consent load, audio_in4; [N1: network_init, incl. Wi-Fi driver init/deinit "prepare" on the main task]
6. RTC/battery first read; configure power4, display4, input4, ui4, draw4, random4; deadline_start; motion task
7. wall clock start; LVGL, buffers, display, indev; launcher/watchface/power GUI bind; storage screen; backlight
8. priority -> 3, WDT, semaphores, wake registrations, publish `sensors.board_ready`, GUI loop
9. later: self-test at +1 s feeds OTA confirmation (main.c:2300-2309); executor and its guard created on first launch; io_worker does faces init and home launch

Ordering hazards (I): io_worker and system_worker run while step 5-8 configure services and register wake pointers (wakes are NULL-safe atomics, V); `gui_wake_semaphore` is a plain pointer set at step 8 and read by other tasks; `elf_service_add` must finish (step 6) before io_worker can trigger the first launch (`core4_boot`, `service_add` rejects afterwards, manager.c:933). H: nothing but BootGuard STABLE/OTA admission enforces that order.

Deinit: there is effectively none. V: tasks system_worker, io_worker, audio, motion, executor are never deleted; only audio_in, network(N1) and diagnostics self-delete. `roundie_board_stop` is used only for failed bring-up (board.c:451-496). Teardown = `esp_restart()` (17 sites in main/, grep), some preceded by `roundie_boot_planned_restart` + io_worker park (power_manager.c:122-129, recovery_diagnostics.c:165-190). Per-app teardown is explicit: manager.c stop_lifecycle/unload (1165-1290). Light sleep: GUI parks panel, launcher unloads foreground app, io_worker parks, [N1 network_suspend 2 s, proceeds on timeout], sleep, guard recheck (power_manager.c:243-330,400-415).

## 8. Responsibilities scattered over several components

| Function | Spread over | Observation |
|---|---|---|
| Admission / "may run, may restart, may sleep" | main/app_runtime.c:42-129, power_manager.c:61-102, recovery_diagnostics.c:127-215, storage claim, elf set_allowed, boot_guard, ota | several overlapping predicates built from the same inputs (V); drift risk (I) |
| Power | R/power (policy), main/power_manager.c, power_gui.c, power_shared.h, R/elf/power4*.c, display4, board wake, main.c leases/features, executor guard recheck | no single owner of the sleep sequence outside power_manager.c (V) |
| Deadlines/alarms | elf/deadline4* (model), main.c:150-275 (timer, NVS, alert tone), render.c alarm overlay (fire+UI), power_manager (wake timer, drift), time | persistence of an ABI service lives in main.c (V) |
| Motion | board/qmi8658, main.c sampler task, elf/motion4*, motion_sampler.c | ABI service's task lives in main.c (V) |
| Audio/mic consent | R/audio, elf/audio4 + audio_in4, main.c NVS switch, launcher indicator, audio_diagnostics | |
| Storage ownership | R/storage claim/owner, io_worker park, app_runtime claim checks, system_worker claim release (main.c:1000-1004), storage_usb/import | |
| GUI wake | 9 separate setters (section 2.3) plus LCD notification | V main.c:2183-2203 |
| GUI composition | main.c (diag screen, loop), launcher, watchface, app_ui, power_gui, storage_mode_screen, update_screen | each polled explicitly from the loop (V main.c:2245-2365) |
| NVS persistence pattern | main.c (deadline, audio), network(N1), time, boot_guard, gauge learning | duplicated dirty-flag + system_worker write (V main.c:210-245,281-319; N1 store_switch) |
| Serial protocol dispatch | main.c prefix chain :818-850, io_worker.c execute :165-180, recovery_diagnostics.c:436-465 | three-level string dispatch (V) |

## 9. Modules with too many responsibilities

| Module | Size | Mixed concerns (V by reading) | Candidate split (I) |
|---|---|---|---|
| main/main.c | 2395 lines, 83 `#include` lines | boot; GUI loop + sleep scheduling; LCD DMA/flush/scaler; diagnostic home screen; touch; deadline persistence; mic persistence; motion task; power4 adapter; RT1 time commands; serial demux; system_worker; gauge restore | boot.c, gui_loop.c, display_port.c, system_worker.c, serial_router.c, service adapters |
| R/elf/manager.c | 1620 lines, ~90 functions | lifecycle FSM; core ABI table (log, alloc, timers, handles, subscriptions, ops, holds); service registry; budgets/latency histograms; loader orchestration; log ring | core4 ABI, registry, lifecycle, telemetry |
| R/elf (component) | 20+ sources | runtime + loader + every ABI service + executor + crash handler; depends on app_ui, audio, storage | services separate from runtime |
| R/launcher/render.c | 1239 lines | launcher list, app view GDMA blit, gestures, quick settings, alarm overlay, watch-face pumping, recording indicator, spinner | view compositor / overlays / list |
| main/power_manager.c | 775 lines | admission, sleep, restarts, storage-mode entry, RW1 protocol | |
| R/elf ui4/app_ui, watchface/store | 893 lines store.c | store + transfer + preference + settings + GUI mailbox | |

## 10. Findings worth follow-up

1. (V) Component-level inversion packages -> main via link-time symbols; packages cannot link without main's implementations and no header in main declares ownership.
2. (V) `rep_executor` docs are stale: storage-io.md:7 says prio 1 (code 2) and audio prio 3 (code 4); m9-stabilization budgets table lists 12288-byte stack (code 65536 PSRAM). It is a dated snapshot, but the "application stack budget 8 KiB" decision predates the change (I: still intentional? P).
3. (V) Priority-4 group: system_worker, motion (core 1), audio, audio_in all above GUI(3)/executor(2)/io_worker(1). system_worker, audio, audio_in are unpinned and may run on core 1 and preempt the executor (I).
4. (V) GUI loop calls into N1 `roundie_network_block` every pass, taking the network mutex (main.c N1 diff); the holder never blocks on the radio, so bounded (I). NVS load and Wi-Fi driver init run on the boot path (N1).
5. (V, N1) `change()` runs `prepare()` (netif + esp_wifi_init/deinit) inside system_worker via RN1 ADD; time not measured (P).
6. (P) Stack HWM missing for io_worker, audio_in, network; motion only as "used" figure; all recorded HWMs predate N1.
7. (P) GDMA/DCD/Wi-Fi interrupt flags; esp_timer task "not found" in RS1 HEALTH.
8. (V/I) TinyUSB task (prio 5, core 1) outranks executor (2) and motion (4) in storage mode; whether either can run in that mode was not traced (P).
9. (V) Desktop simulator drift: platform/linux/power_worker.c:78-87 says the desktop never runs an application and admits light sleep without an app-state condition, but platform/linux/app_runtime.c runs apps with `--native-apps`.
10. (V, host only) platform/linux/audio.c:128 reads `stream.closing`/`stream.client` without stream_mutex while other threads write `closing` under it (C data race).

## 11. Linux desktop simulator (platform/linux, components/roundie_elf/linux). Added in follow-up; all V

| Thread / handler | Creator | Does | Board counterpart |
|---|---|---|---|
| main = GUI (+ script, lab) | desktop.c main/run_core | LVGL, SDL, Vulkan, input, power GUI half | GUI task |
| system_worker | desktop.c:1832 | apps poll (packages seams, watchface, storage4, draw4, app log), packages, launcher, power worker, clock/battery, face/time mailboxes | system_worker **and** io_worker (no io_worker here) |
| executor (detached, never ends) | elf/linux/executor.c:186 on first launch | one-slot request + manager steps; 64 KiB signal stack | rep_executor |
| audio (detached) | platform/linux/audio.c:294 | SDL playback, 5 ms poll | audio task |
| fault_handler (SIGSEGV/BUS/ILL/FPE) | platform/linux/app_runtime.c:148 | names the app, restores previous action | panic handler + crash record |

| Lock | Protects |
|---|---|
| elf/linux/executor.c:25 mutex+cond | pending request, kick |
| audio.c:53 stream_mutex; :58 status_lock | stream/ring; status (order stream_mutex -> status_lock in stream_release) |
| clock.c:29 lock; :46 zone_lock | emulated RTC/wall state; zone |
| vhw.c:39 lock (+2 atomics for signal context) | virtual hardware model |
| desktop.c:474,515,583 | face mailbox, time mailbox, battery sample |

No motion task, BootGuard, OTA or capture. Reimplemented rather than shared (scattered responsibility): touch retry and quick settings (desktop.c:359-401,633-672), battery sample (:599-631), RT1 dispatch (:528-575), power worker (power_worker.c), app runtime flow (app_runtime.c), audio service (audio.c; stream policy shared). Virtual time: platform.c follower/gate atomics couple GUI, worker and script.
