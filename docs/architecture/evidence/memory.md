# Roundie memory audit (read-only)

Trees: `/home/user/roundie` = `52394dd` (= origin/eabi). "N1" = `/home/user/roundie-n1` = `d2c4f73` (claude/network-n1, not merged).
IDF `/home/user/esp-idf` (v6.1). No board run by this audit; every "M" figure is quoted from project docs.
Labels: VERIFIED (V, file:line or doc§), DECISION (D), INFERENCE (I), HYPOTHESIS (H), PENDING (P). M = measured on board (cited).
Abbrev: IHA = docs/internal-heap-audit.md, MS = docs/memory-series.md, N0 = docs/n0-wifi-memory.md.
Status groups: **CUR** = eabi 1.85B `rep`; **EXP** = spikes/N1 branch; **PLAN** = not implemented.

## 0. Hardware and measurement basis

- V: both boards ESP32-S3, **8 MB Octal PSRAM** 80 MHz, 16 MB flash (board sdkconfig.defaults). Free PSRAM ~7.0 MB at run time (MS).
- V: `rep` profile: XIP from PSRAM, external .bss, -O2 (sdkconfig.rep.defaults). Firmware text/rodata execute from PSRAM, so part of the 8 MB is a **reservation** (size not broken down, P).
- V: defaults in force: SPIRAM_USE_MALLOC, ALWAYSINTERNAL 16384, RESERVE_INTERNAL 32768 (IDF Kconfig.spiram.common; nothing in sdkconfig* overrides). Plain `malloc()` <= 16 KiB goes to internal RAM.
- V: gate metric = `heap_caps_get_minimum_free_size(INTERNAL|8BIT)` >= 65536 (main/recovery_diagnostics.c:76; IHA §2, §9.2; docs/m9-stabilization.md:51).
- **Measurement artifacts** (read before using any number):
  - V (source, IHA §9.4; board check P): `boot_min` is ~32 K pessimistic: the 32 KiB reserve region is added after start-up with min=0. MS records `boot_min` 33,215 B / 32,859 B under `free` before network start.
  - V (MS): `boot_min` sums per-region lows from different moments; not a level ever reached. Lowest simultaneous free (`phase_min`) is higher.
  - V (MS region table): INTERNAL|8BIT includes an RTC-fast region (0x600fe030, 7,740 B free) that is **not DMA capable**, and the 32 K reserve region. "Free internal" therefore overstates general DMA-usable DRAM (spike `dma_free` is ~7.7-8.3 K below `free`).
  - IRAM code shares DIRAM (341,760 B total) with .data/.bss/heap; never add IRAM, static DRAM, heap and DMA figures together.
- Static DIRAM, 1.85B `rep`: 234,930 (c46a268) -> 187,762 (step 1) -> **139,010** (step 2) (IHA §9.1/9.4, build figures). Not re-measured for 52394dd (P).

## 1. Resource inventory

Lifetime: SYS = boot..reset; LP = lazy permanent; SVC = while service on; INST = per app instance; OP = per operation; TR = transient.
"static?" = can/should be static. All sizes bytes. Stacks in `xTaskCreate` are internal.

### 1.1 Internal RAM: permanent (CUR)

| Resource (owner) | Size | Caps / why internal | Life | Alloc -> free | OOM | Share / static / reuse |
|---|---|---|---|---|---|---|
| IRAM text (IDF, spi_flash, FreeRTOS, hal, heap, panic handler) | ~64.7 K `.text` in `rep-nodev` at pre-step-2 (IHA 9.1) | IRAM; cache-off/ISR paths | SYS | link | build fail | static already; step 3 removal reverted (GUI FAIL, MS) |
| .data + .bss | part of 139,010 static DIRAM | DRAM | SYS | link | build fail | cold buffers moved to PSRAM (main/psram_cold.lf, cold_bss.h) |
| main task stack (GUI/LVGL) | 8192 | internal | SYS | IDF -> never | boot fail | low mark 2,188 free (IHA §5) |
| system_worker stack (USB, OTA, NVS) | 12288 | flash writes | SYS | main/main.c:1927 -> never | Safe Mode, OTA startup_failed | 6,044 free (IHA §5) |
| io_worker stack + queue (2 lines) | 12288 + queue | flash writes | SYS | main/io_worker.c:306,314 | Safe Mode; `BUSY` | 5,180 free |
| audio task stack | 4096 | task | SYS | components/roundie_audio/audio.c:487 | speaker init fails | reserved so alarm allocates nothing own |
| motion task (1.85B) | 2560 | task; core 1 | SYS | main/main.c:596 (called :2002) | motion service absent | 1,128 free |
| esp_timer / ipc0 / ipc1 / idle / event tasks | 3584 (3,436 free) / 1536x2 / IDF | internal | SYS | IDF | boot | IPC raised by D 2026-12-17 (sdkconfig.defaults) |
| LVGL draw buffers 1.85B: 2 x 14,400 | 28,800 | INTERNAL+DMA (QSPI) | SYS | main/main.c:2072,2082 -> never | headless_recovery | static possible; no gain |
| LVGL buffers 1.75C (I, not measured): canvas 12,240 + 2 x 44,736 DMA + 932 carry | ~57.9 K | INTERNAL / DMA | SYS | main/main.c:2052-2059 | headless_recovery | **+29 K over 1.85B** (docs/display-o2-240-candidate.md ~138-145) |
| SPI bus/panel IO, I2C master, GDMA, LCD async-memcpy descriptors | not itemized (panel step -1.8 K, IHA §4) | driver, ISR, DMA | SYS (memcpy LP: launcher/render.c:506) | IDF | init error | shared I2C bus |
| USB Serial/JTAG rings | 2048+2048 (dev OTA/recovery) else default rx / 512 tx | ISR | SYS; absent in storage mode | main/main.c:933-945 | - | - |
| I2S speaker DMA 6 x 960 + descriptors | ~5.8 K | DMA | SYS | board.c:777 | speaker fails | kept deliberately for alarms (docs/audio.md) |
| I2S mic DMA idle 6 x 240 (1.85B) | ~1.4 K | DMA | SYS | board.c:851-866 | warn, stays full size | reconfigured per session |
| codec library objects (esp_codec_dev 1.6.2: ES8311, ES7210) | not itemized | malloc | SYS | board.c -> never | codec init error | - |
| NVS page cache, LittleFS caches, VFS, newlib, heap TLSF metadata | not itemized | default malloc | SYS | IDF / littlefs (roundie_storage/storage.c:93) | mount/NVS error | P: no per-component figure |
| Watch face / launcher / boot guard / crash state | not itemized post step 1 | DRAM; RTC no-init for deadline, guard | SYS | static | - | - |
| Wi-Fi netif + event loop + one-time locks (EXP N1) | 8,540 (M, MS "N1 retest"; 31 allocs 8,589) | internal (tcpip 3,684, evt 2,916 stacks) | LP (IDF cannot delete) | N1 idf/service.c:139 `prepare()` (boot if stored network+on, else first add) | log, retried later | - |

### 1.2 Internal RAM: service / operation

| Resource | Size | Life | Alloc -> free | OOM | Note |
|---|---|---|---|---|---|
| capture task stack + TCB | 3072 | SVC (session) | capture.c:306 -> task exit | `ESP_ERR_NO_MEM` (audio.md) | - |
| mic DMA recording 6 x 960 | +4,320 over idle | SVC | board.c:866 | NO_MEM | - |
| audio self-test (diag) | 3072 stack + struct | TR | audio.c:802,808 | error | dev only |
| dev tasks: mic_test 4096, dev_burn 2048, stall_probe, fsbench | - | TR | audio_diagnostics.c:226, io_worker.c:396 | error | `rep` only |
| storage bench buffer | chunk | TR | storage_bench.c:539 INTERNAL | error | dev |
| USB storage import state | ~20.2 K (IHA §5) | LP (storage mode until reboot) | storage_import.c:233; status copy storage_mode_screen.c:101 | screen says so, drive not started | exclusive with apps/Wi-Fi |
| TinyUSB device task, CDC/MSC driver | not measured | SVC (storage mode) | storage_usb.c:240-275 | `fail()` step | P |
| REP4 storage job data: plain `malloc(length<=4096)` | up to 4 jobs x 4 KiB = 16 K | OP | roundie_elf/storage4.c:130,353 -> :278,:500 | REP_ERR_NO_MEMORY | **lands internal** (ALWAYSINTERNAL); outside heap quota (I) |
| Wi-Fi driver on (EXP) | scan: -35,148 (M, MS step1+netspike); old config 50.6 K (N0) | SVC | N1 service.c:207 -> esp_wifi_deinit | radio error event | static RX 4 buffers are internal DMA |
| N1 network worker stack | 4096 | SVC (while wanted) | service.c:303 -> self-delete | log only; **no retry until next kick** | - |
| TLS session (EXP) | 5.6..10 K with spike's external mbedTLS alloc (N0) | OP | mbedTLS | connect error | see finding P1-1 |
| lwIP/Wi-Fi heap | PSRAM first via SPIRAM_TRY_ALLOCATE_WIFI_LWIP (N1 sdkconfig.rep.defaults:47) | SVC | - | falls back to internal | - |

### 1.3 PSRAM and executable memory (CUR)

| Resource | Size | Life | Alloc -> free | OOM | Note |
|---|---|---|---|---|---|
| XIP copy of firmware text/rodata | ~image size (P) | SYS reservation | IDF boot | boot fail | - |
| LVGL built-in pool | 49,152 | SYS | main/lvgl_pool/roundie_lvgl_pool.h:8 (only if XIP, CMakeLists.txt:100-103) | LVGL assert -> reset; at runtime `LV_USE_ASSERT_MALLOC` | GUI task only; non-XIP builds (`legacy`) keep it internal .bss |
| Cold .ext_ram.bss (diag buffers, core4, launcher, packages, UI, watchface) | ~47 K in variant 2 (N0) | SYS | link | - | no ISR/DMA/lock inside (psram_cold.lf rule) |
| audio PCM static buffers | 4 x 2xCHUNK i16 + capture 2 | SYS | audio.c:189,272,340,757; capture.c:137 | link | EXT_RAM_BSS |
| audio stream ring / capture ring | 16,384 each | OP | audio.c:585 / capture.c:270 -> at close | open returns 0 / NO_MEM | 85 ms at 48 kHz stereo |
| executor block: 64 K guard (unmapped) + 64 K stack | 131,072 aligned 64 K | LP (never returned) | idf/executor_stack.c:94,152 | native apps disabled | guard page is **reservation**, not leak |
| ELF input buffer | <= 65,536 | TR | app_runtime.c:162 / packages/manager.c:185 -> executor.c (free after execute) | launch error | M: freed, PSRAM returns exactly (MS 882ebcd) |
| ELF text+data image (PSRAM executable mapping) | code <=16 K, data <=16 K | INST | esp_elf_relocate -> esp_elf_deinit (idf/loader.c) | `loader-relocation` | no MALLOC_CAP_EXEC heap (docs/elf-loader.md) |
| SDK heap (app `alloc`) | quota 4096 incl. headers | INST | manager.c:511 -> release/unload | REP_ERR_LIMIT / NO_MEMORY; **no internal fallback** | - |
| draw frames | <= 518,400 quota | INST | draw4.c:265 (64-aligned) -> :191/:211 | attach fails | - |
| draw resources | <= 196,608 | INST | draw4.c:492 | error | draw4.c:44 |
| ABI4 canvas pixels | w*h*2 | INST (view) | app_ui/render.c:424 -> :563 | widget create fails | - |
| launcher full view | 360x360x2 = 259,200 | SVC (view) | launcher/render.c:677 -> view_delete :647 (kept if DMA stuck :628, deliberate) | frame dropped | GDMA to PSRAM |
| face package buffer | <= 65,536+header | SVC | watchface/store.c:223 | `face-memory` | "stays allocated until restart" in one path (gui.c:655) |
| package ELF validate buffer | <= 64 K | OP | packages/manager.c:185 | install fails | - |
| USB storage RAM volume | 1 MiB | LP (mode) | storage_usb.c:229 | `volume memory` | freed by reboot |
| dispatch histograms (opt) | sizeof | LP | manager.c:184 | warn | default n |
| diag buffers (heap audit stack 4 K, elf_diagnostics, mic 4 K) | small | TR/SYS | heap_audit.c:79; elf_diagnostics.c:82,470,549 | error | dev only |
| HTTPS client stack (EXP spike) | 8192 PSRAM; >3.6 K free | OP | netspike net_spike.c | - | N1 has no HTTP yet; PSRAM stack must not be used on core 1 below executor (audio.md) |

Third-party: lvgl 9.5.0 (pool PSRAM, draw buffers internal), elf_loader 2.1.0 (internal allocations not inspected, P; component source not in tree), esp_codec_dev 1.6.2, esp_tinyusb 3.0.0, littlefs 1.22.2 (main/idf_component.yml, component ymls, dependencies.lock).

## 2. Fragmentation / permanent / reservation / leak / artifact

- Permanent (not leaks): netif+event loop+locks (N1), executor block, import state, driver buffers.
- Reservation: 32 K DMA/internal pool; 64 K guard page; speaker DMA + audio stack (alarm); XIP copy.
- Fragmentation: M: largest block 118,784 -> 81,920 after first Wi-Fi session on 4a5184c (MS); attributed to a small lock at 0x3fcd5430 (I in source doc); `d2c4f73` pre-creates it, **effect unmeasured** (P). M: largest fell to 8,192 under TLS (N0, old config); >=59,392 after step 2 (MS HTTPS). Largest runtime contiguous need today is small (LCD buffers are permanent).
- Leak: none shown. M: internal free returns over 13 Wi-Fi releases (~0.3 K retained once, IHA 9.4); apps: PSRAM/internal return exactly (MS 882ebcd); N0 deinit keeps ~1.3 K (N0).
- Artifacts: boot_min (§0); REP4 `memory stable across cycles` FAIL with Wi-Fi toggling = instances start in different states (IHA 9.4), suite stays 63/64.

## 3. Scenario matrix (1.85B `rep` unless said)

Margin = `boot_min` - 65,536. Rows without a number are **not measured**. "fixed" = resident before activation.
Admission: A = allowed, R = required, X = exclusive, J = rejected (by code).

| Scenario | Fixed / activation / peak | Residue | Policy | Evidence; margin |
|---|---|---|---|---|
| Boot | app_main 168,891 free (pre-step) ; OTA self-test needs 16,384/8,192/131,072 PSRAM | - | R | IHA §4; main/main.c:2301-2303. Current boot trace P |
| Idle (step 2, 60 s) | free 204,891, min 171,532, largest 131,072 | - | R | M (MS step 2): **+105,996** |
| Idle after audio-on-demand | free 219,215, largest 143,360 (+14,324) | - | R | M (MS 9316af1); boot_min not given (P) |
| Watch face | LVGL pool PSRAM; no internal activation noted; pool guard 12,288 | face buffer until restart | A | face changes in step 2 smoke M; no per-state internal min (P) |
| Active ELF app | internal activation ~0 (before == relocated); PSRAM: image, heap <=4 K, frames | none | A, one instance | M (MS step 1: 581 samples; lowest 155,679 on step 1) |
| ELF load/unload | TR input <=64 K PSRAM | 0 | A; J if <49,152 internal | M 882ebcd |
| Heavy GUI (BENCH) | no new internal; frame buffers permanent | 0 | A | M GUI gates (MS); app UI heavier than tests P |
| Audio play (app stream) | +16 K PSRAM ring; internal codec objects only | 0 | A; 2nd sound J except system preempt | M (MS 9316af1) no internal figure for peak (P) |
| Record | +3 K stack +4.3 K DMA (~7.8 K, I) | returns to 218,939..219,207 | A; J if other rate held | M residue; peak P |
| Play + record | sum of both rows, shared clocks, one rate | 0 | A | M functional; no heap min (P) |
| IMU | motion task already resident | 0 | A | REP4 motion PASS; no separate figure |
| Storage (REP4 I/O) | <=16 K internal job copies (I); io_worker stack resident | 0 | A | M transient <=5.4 K below floor (IHA §4, old build) |
| Wi-Fi idle-configured (N1) | +8.5 K LP | 8.5 K | A | M 193,515 free; with failed connect `boot_min` 122,008: **+56,472** (MS N1) ; d2c4f73 P |
| Wi-Fi scan/on (EXP netspike step 2 + REP4) | driver ~35 K | deinit returns | A | M boot_min 102,660: **+37,124** (MS) |
| Wi-Fi connected, real hotspot, N1 service | - | - | - | **P** (N1 never run with hotspot) |
| HTTPS idle (spike, `rep-nodev`) | - | - | - | M 115,872: **+50,336** (other profile) |
| **Wi-Fi+HTTPS+app (REP4)** (spike, step 2 + 882ebcd) | peak incl. TLS; largest >=59,392; dma_free low 120,431 | - | PLAN (N2) | M 96,140: **+30,604**. Worst measured CUR-compatible figure. Not N1 code; predates audio-on-demand |
| + audio play | ring PSRAM; codec small | - | PLAN | P; I: close to +30 K |
| + record | ~-7.8 K more | - | PLAN | I: ~+23..37 K (depends on whether 9316af1's +14 K applies). Not measured |
| System alarm at peak | speaker path pre-reserved; codec open small internal | 0 | R, preempts app session only | M latency 46-86 ms, not under Wi-Fi/TLS (P); rejection cases: finding P2-2 |
| OTA (USB serial) | static update view; no redraw; sequential writes | reboot | X-ish: Wi-Fi blocked in N1 (main.c N1 `roundie_network_block(UPDATE)`) | M pass, no heap min recorded (P); worker stack min 2,200 of 8,192 old doc ota.md:486 |
| USB storage mode | +20.2 K import LP, 1 MiB PSRAM, TinyUSB | until reboot | X: no USB-SJ, apps n/a, N1 does not init network | M smoke pass, no internal min (P) |
| Light sleep/wake | app parked/unloaded first; radio stopped (N1, <=2 s wait); RAM retained | 0 | J with audio/OTA/inhibitor | old M stable 166,643 (power-management-m8-b.md:295); current P |
| Future streaming + MP3 (PLAN) | Wi-Fi+TLS as above; decoder state/stack ~10-35 K if careless, rings >=64 K in PSRAM | - | PLAN | **H only**. I: from 96,140 minus network worker 4 K and decoder stack 4-8 K -> ~84-88 K if decoder state/buffers are PSRAM; margin ~+18..22 K. Needs spike |
| Legacy (non-XIP) profile, 1.75C | +48 K pool internal (legacy), +29 K buffers (1.75C) | - | - | **never measured** |

Remaining budget summary (D/I): proven headroom above 65,536 is **30,604 B** for the worst measured combination (spike). IHA 9.3 proposes a 124 K reserve (not confirmed by owner; not reached, D pending). Do not subtract scenario deltas from idle and add them: most share permanent blocks.

## 4. Thresholds (nothing changed)

| Value | Defined / enforced | Origin | Justified now? |
|---|---|---|---|
| 65,536 B internal floor | docs/m9-stabilization.md:51; IHA; MS. **Not enforced in firmware or CI**; only read from HEALTH in manual runs | M9 emergency reserve (D) | Keep as acceptance gate. Gap: no automatic check (P2-1); metric quirks §0 |
| 49,152 B internal free, ELF admission | components/roundie_elf/idf/loader.c:37 (literal); enforced manager.c:1527 -> `executable-memory-reserve`; documented docs/elf-loader.md:145 | pre-floor loader rule ("Require 48 KiB"); no measurement cited | **Weakly**. M: a launch uses ~0 internal (before==relocated). It is below the floor, checks current free (not largest block/DMA), and never triggers above the floor. It did act in N0 (free ~29 K). IHA 9.4 says to derive from measured launch need: still open. Also elf_loader/executor internal needs not itemized; dispatch gates P |
| PSRAM free >= 65,536 + code + data; exec largest >= code | loader.c:38-39 | loader design margin (section padding) | Reasonable; does not cover later draw frames/resources (those fail on their own) |
| OTA self-test: internal >= 16,384, largest >= 8,192, PSRAM >= 131,072 | main/main.c:2301-2303 | boot-health "is it alive" check | Too low to guard the floor: an image violating 64 K confirms itself. Intentional liveness check or not: D needed |
| LVGL pool 48 KiB, >=1.25 x peak 34,092 | sdkconfig.defaults CONFIG_LV_MEM_SIZE; tests/test_lvgl_pool.py | P1 heap audit | Holds for measured workload. Since pool is PSRAM in `rep`, the internal-saving rationale is gone there (can grow, D) |
| Face MEMORY_RESERVE 12,288 (+512/element) | watchface/declarative.c:9,220,239 | LVGL pool headroom for launcher/system | OK (LVGL pool, not internal) |
| App quotas: heap 4,096; frames 518,400; resources 196,608; storage 65,536 (flash) | main/Kconfig.projbuild; draw4.c:44 | D (2026-12) | PSRAM-only; heap quota can grow now it is PSRAM (D) |
| ELF file 65,536; face package 65,536; face resources 49,152 (format limit, **not** the loader value) | roundie_elf_validate.h:6; roundie_face_format.h:14,31 | format limits | Unrelated to internal floor |
| SPIRAM_MALLOC_RESERVE_INTERNAL 32,768; ALWAYSINTERNAL 16,384 | IDF defaults | not chosen by project | Reserve: keep (IHA 9.4). ALWAYSINTERNAL: system-wide, unmeasured lever (N0 did not propose) |
| 256 KiB package/face storage reserve | roundie_packages.h:6; watchface/store.c:25 | flash, not RAM | n/a |

## 5. Findings

**P0: none found** (no demonstrated floor violation, leak or unsafe internal allocation in CUR).

**P1-1 (EXP, before merging/adding HTTPS)** `roundie-n1/sdkconfig.rep.defaults:42-58` says it is "the configuration measured with HTTPS", but omits `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`, `CONFIG_MBEDTLS_DYNAMIC_BUFFER` (and cert/time options) present in the spike's `sdkconfig.netspike.defaults` (origin/claude/project-thread-qfvme1). No sdkconfig in N1 sets them; IDF default is internal mbedTLS allocation (components/mbedtls/Kconfig:166-168). N1 has no TLS consumer yet, so latent. With default allocation the 96,140 B figure does not transfer (I). The step-2 netspike patch used for that figure is not in git (MS: trace-archive, local), so its exact options cannot be checked (P).

**P1-2 (CUR/EXP, evidence gap)** The floor is proven only for spike code. No measurement of: N1 `d2c4f73` (boot-time `esp_wifi_init` in `prepare()`, roundie-n1/components/roundie_network/idf/service.c:139-156), real-hotspot N1, any Wi-Fi/TLS with audio, record or alarm, OTA/USB storage minima, 1.75C, `legacy` profile. 1.75C display buffers are ~29 K larger (main/main.c:2040-2059) and the legacy profile keeps the 48 K pool internal (CMakeLists.txt:100).

**P2-1** Floor not enforced: only main/main.c:2301-2303 (16 K/8 K) gates OTA confirmation; no CI/hardware-runner assertion on 65,536 found in tools/ (grep).

**P2-2** System alarm can be silently dropped: `request_sound` preempts only application stream sessions (components/roundie_audio/audio.c:434-470); with a tone/melody/diag stream running it returns ESP_ERR_INVALID_STATE and `deadline_alert` only logs (main/main.c:202-204). Not memory-driven. Documented for the diag stream (MS 9316af1).

**P2-3** ELF admission 49,152 unjustified/unaligned with the floor (loader.c:37; §4).

**P2-4** REP4 storage copies use plain `malloc` -> internal, up to 16 K, outside quota and absent from the audit tables (storage4.c:130,353). I; verify with a 4-job 4 KiB trace.

**P2-5** Free-heap figures include non-DMA RTC RAM (~7.7 K) and the 32 K reserve; `boot_min` ~32 K pessimistic (§0). RS1 HEALTH reports no DMA free/largest and no system_worker/io_worker DMA view (recovery_diagnostics.c:70-85; MS).

**P2-6** N1 worker creation failure is log-only with no retry until another kick (idf/service.c:303-306).

Doc drift: IHA §5/§9.1 tables describe pre-step-2 placement (LVGL pool internal, audio 25.6 K, variant-1 Wi-Fi); IHA 9.4 says "static view not built yet" though it is (main/update_screen.c).

## 6. Missing board measurements

1. Current eabi 52394dd baseline: static DIRAM; `boot_min`, `phase_min`, DMA free/largest at idle, face, app, REP4.
2. Record and play+record heap minima (and largest block).
3. N1 `d2c4f73`: boot with stored network; before/after largest block; hotspot connect; scan; disconnect cycles.
4. HTTPS on N1 configuration (after mbedTLS options), with REP4 app + audio stream + recording + alarm firing (the true peak).
5. OTA (USB) and interrupted OTA internal minimum + system_worker stack mark; Wi-Fi blocked during update.
6. USB storage mode: internal minimum, largest, TinyUSB stack mark.
7. Light sleep/wake with N1 radio stopping; residue.
8. 1.75C everything (board unavailable per IHA/roadmap); `legacy` profile if still shipped.
9. ELF launch internal delta incl. elf_loader allocations (to set the admission threshold).
10. `heap_caps_print_heap_info` at start of app_main to confirm the 32 K accounting artifact (IHA 9.4).
11. XIP PSRAM reservation and lowest PSRAM with 512 K frames + 192 K resources.
