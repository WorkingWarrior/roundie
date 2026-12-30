# Internal heap audit (P1, ABI 4 freeze blocker)

Status (2026-12-29): **M9 minimum met on 1.85B `rep` in the REP4 suite**
(76,540 B, section 8), after proposals 3 and 1 (48 KiB pool). Before that,
the audit's finding was: the M9 requirement
(at least 64 KiB of internal free heap under every workload,
[m9-stabilization.md](m9-stabilization.md) section 1) is violated on the 1.85B
`rep` profile. The budget is unchanged. Recovery needs the decisions in
section 7. Decision of 2026-12-17 ([roadmap.md](roadmap.md)): P1 and a blocker
for freezing ABI 4.

## 1. Evidence

| Source | What | Where |
|---|---|---|
| M9 rebuild, b0745ae, 0.3.57-hist | linker map, symbols | rebuilt from `git archive`, same IDF commit |
| CI build, 1.85B `rep` and `rep-nodev` (2026-12-17) | `esp_idf_size` | `build-ci/` |
| 0.3.212-eabif (current source) | symbols | `idf.py -DROUNDIE_PROFILE=rep` |
| 0.3.209-heapaudit (`ROUNDIE_HEAP_AUDIT=y`) | every new internal low with its time; regions at 90 s; full rep4 diagnostics, 64 PASS, 0 FAIL | `trace-archive/eabif/heapaudit/` |
| 0.3.210-heaptask (also `HEAP_TASK_TRACKING`) | allocations per task (partial, see section 6) | `trace-archive/eabif/heaptask/` |

All runs were on board 28:84:85:87:98:7C. The metric is
`heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)`, the
same one as M9 (`recovery_diagnostics.c`). The audit build adds one task, and
its stack is in PSRAM. It uses about 0.4 KiB of internal heap for the TCB and
the timer.

## 2. Is the M9 number comparable? (verified)

- The metric and the profile are the same: `rep`, 1.85B, minimum-ever since
  boot.
- The workload is different. M9 used the M8 smoke run. Today's figure is the
  rep4 diagnostic suite.
- The difference does not matter here. 91 % of today's deficit is already
  allocated 1.45 s after boot, before any workload runs (section 4). The boot
  floor alone (45,320 B) is below 64 KiB.

| | M9 (0.3.57) | Now (0.3.209 / 0.3.212) | Change |
|---|---|---|---|
| Static DIRAM (`esp_idf_size`) | 208,686 | 266,850 (CI `rep`) / 267,682 (audit) | +58,164 / +58,996 |
| of which `.bss` | 131,024 | 180,168 | +49,144 |
| of which `.data` | 19,163 | 22,839 | +3,676 |
| of which IRAM text | 58,499 | 63,843 | +5,344 |
| Internal free when `app_main` starts | not measured | 168,891 | |
| Internal free after boot | 155,455 | 77,351 | −78,104 |
| Minimum-ever internal free | 122,240 | 39,908 (diagnostic run) | −82,332 |

Derived, not measured: the heap gets the DIRAM left after the static
sections. So M9 had about 227 KiB at `app_main` (168,891 + 58,164), and its
run-time allocations were about 105 KiB (227 − 122). Today's are 129 KiB
(168.9 − 39.9). The loss is about **58 KiB static plus 24 KiB dynamic**.

## 3. Static growth since M9, per archive (verified, linker maps)

| Archive | M9 | Now | Change | Cause (main symbols) |
|---|---|---|---|---|
| libmain | 40,087 | 63,066 | +22,979 | diagnostic buffers (below), gauge telemetry 3,076, storage import and status 7,712 + 6,232 + 6,232 |
| libroundie_elf | 2,060 | 18,518 | +16,458 | ABI 4 `core4` 6,848, `log_ring` 5,388, manifest/services 996 |
| watchface | 0 | 4,040 | +4,040 | new component |
| esp_system | | | +3,262 | IPC stack 1,536 ×2 (decision 2026-12-17), crash context |
| launcher | | | +3,028 | status/model/before/after 1,504 ×3, 1,120 |
| audio | | | +2,230 | 1,024-byte PCM/stereo buffers |
| spi_flash | | | +1,980 | IDF |
| roundie_storage | 0 | 1,211 | +1,211 | new |
| packages, board, esp_timer, boot_guard | | | +2,928 | |

Symbols of 1 KiB or more today: 41 symbols, 160,598 B. The largest is the
LVGL built-in pool `work_mem_int` at 65,536 B (`CONFIG_LV_MEM_SIZE_KILOBYTES=64`,
unchanged since M9). About 30 KiB are development diagnostic buffers: reply,
response and navigation buffers in `gui_`, `package_`, `recovery_` and
`audio_diagnostics`, `mic_dump` 4,096, `storage_bench` `chunk` 4,096,
`stall_probe`, `face`. The CI `rep-nodev` build, without the development
services, has 29,332 B less DIRAM than `rep` (237,518 against 266,850).

## 4. When the minimum is reached (verified, 0.3.209, 4 normal boots, same steps and values)

| Time after boot | Step (log line just before) | Internal free | Largest block |
|---|---|---|---|
| 0.05 s | `app_main` starts | 168,891 | 73,728 |
| 0.57 → 0.61 s | system worker, io_worker, USB Serial/JTAG driver | 165,103 → 132,779 (−32.3 K) | 59,392 |
| 1.09 s | ST77916 panel | 130,603 | 57,344 |
| 1.35 → 1.43 s | I²S full duplex, speaker, ES7210 microphones, gauge | 124,239 → 107,231 (−23.4 K) | 34,816 |
| 1.45 s | LVGL PARTIAL, 2 × 14,400 B internal DMA buffers | 77,351 (−29.9 K) | 31,744 |
| 13.5 s | registry and package status | 75,927 | 31,744 |
| 102–108 s | diagnostics: storage-prepare | **39,908** minimum, 71,939 free | 31,744 |

- **Persistent:** 91,540 B allocated during boot (168,891 − 77,351), held for
  the whole run.
- **Transient:** at most 5.4 KiB below the post-boot floor in the full
  diagnostic run (the storage-prepare step; io_worker peaks 1,340 B,
  section 6). Normal operation stays within 2 KiB of the floor.
- **Fragmentation:** after boot the largest block is 31,744 B of 77,351 B
  free (41 %). Nothing in the measured paths needs more than 14,400 B
  contiguous. Fragmentation is not today's cause, but it limits any future
  single allocation above 31 KiB.

One boot of the five was a Safe Mode boot during the suite's intended
fault-injection steps. It starts without LittleFS, audio or the
workers' services, and its floor was 102,867 B. It is not a measurement of
normal operation.

## 5. Cost per subsystem (internal RAM)

| Subsystem | Static | Boot allocations | Total | Constraint |
|---|---|---|---|---|
| LVGL pool | 65,536 | | 65,536 | GUI task only; no ISR, no Flash-disabled path |
| LVGL draw buffers | | ~29.9 K | ~29.9 K | DMA-capable (SPI LCD); see 7.3 |
| Audio (I²S DMA 12 × 992, tasks, buffers) | ~2.2 K | ~23.4 K | ~25.6 K | DMA and ISR: internal |
| System worker + io_worker stacks, USB rings | | ~32.3 K | ~32.3 K | they do Flash writes (OTA, LittleFS): stacks must stay internal; USB rings are filled by the ISR |
| Development diagnostics (`rep` only) | ~29.3 K | | ~29.3 K | none: no DMA, no ISR |
| ABI 4 runtime (`core4`, `log_ring`, manifest) | ~13.2 K | | ~13.2 K | check: `log_ring` may be written from the log hook in any context |
| USB storage import state | ~20.2 K | | ~20.2 K | used only in storage mode |
| Launcher, watch face | ~7.1 K | | ~7.1 K | GUI task |

Stack marks after the full diagnostic run (free bytes):
- system_worker 6,044 of 12,288;
- io_worker 5,180 of 12,288;
- main 2,188 of 8,192;
- esp_timer 3,436 of 3,584;
- motion 1,128 of 2,560;
- rep_executor 62,096 of 65,536 (PSRAM).

## 6. Tooling finding (verified): task tracking trips the interrupt watchdog

0.3.210-heaptask panicked 90 s after boot with
`Interrupt wdt timeout on CPU0`. The backtrace (addr2line, the build's ELF):

1. `system_worker_wait` calls `esp_vfs_select`, which calls
   `unregister_select` (IDF `usb_serial_jtag_vfs.c:450`).
2. That function calls `free()` inside `portENTER_CRITICAL`.
3. `free()` goes to `heap_caps_update_per_task_info_free`, which takes the
   task-tracking mutex (`heap_task_info.c:407`).
4. At that moment the audit dump held that mutex while printing.

The boot guard entered Safe Mode (`core`). Before any action, the crash record
and the cause were saved in `trace-archive/eabif/heaptask/`. Recovery was
CLEAR, then REBOOT, then OTA to 0.3.212-eabif, which is VALID and in normal
mode.

The first SELECT of ota_0 was sent before CLEAR, against the order in
[safe-mode.md](safe-mode.md), and left ota_0 INVALID. The OTA overwrote that
slot. No data partition was touched.

What this means:
- Production and CI firmware are not affected: `HEAP_TASK_TRACKING` is off.
- The per-task dump is cut off after `main`. It shows that `main` holds about
  109 KiB of internal memory (88,832 + 20,216), most of it stacks and buffers
  that `main` created for other tasks (blocks of 34,816, 14,848, 12,800, 4,352
  and 12 × 992).
- The Kconfig help of `ROUNDIE_HEAP_AUDIT` records the hazard.

## 7. Recovery proposals (each needs its check first)

Target: post-boot floor at least 64 KiB plus the measured 5.4 KiB transient
plus a margin. That means recovering about **30 KiB** on `rep`.

1. **LVGL pool 64 KiB.** First measure its peak use (`lv_mem_monitor`
   `max_used`) over the launcher, the watch faces and the app UI. Then either:
   - shrink it to the peak plus a margin; or
   - move it to PSRAM (`LV_MEM_ADR`, or allocate it at boot).
   Either option needs a render benchmark on the device (the 3E/O2 display
   tests). Expected gain: 16 to 64 KiB. This is the largest lever.
   **Applied: 48 KiB internal** (the PSRAM pool failed its test, section 8).
2. **Development diagnostic buffers, about 29 KiB, `rep` only.** Allocate them
   when the diagnostic command runs, or put them in PSRAM
   (`SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY` plus `EXT_RAM_BSS_ATTR`, a build
   configuration change). Each one needs a check that no ISR,
   Flash-disabled path or DMA uses it. Production `rep-nodev` already lacks
   them.
3. **USB storage import state, about 20 KiB.** Allocate it only when storage
   mode is entered. In that mode the GUI shows only the storage screen.
   **Applied (5296bed).** The importer state and its status copies are
   allocated from internal RAM when storage mode starts and never freed;
   if that fails, the drive is not started and the screen says so.
   Verified: six firmware variants build with 0 warnings; the 1.85B `rep`
   map has no import `.bss` left (DIRAM 266,866 → 246,690 B static);
   host tests 352 pass, 0 fail; free internal heap after boot 77,119 →
   97,279 B (0.3.218, one boot). Device smoke 2026-12-29, 0.3.218: storage
   mode entered over RS1, the volume mounted on Linux, a package copied to
   `Inbox`, eject, `INSTALL` on the status port, result `installed`, return
   to normal mode VALID with no application faults.
4. **Worker stacks.** Apply the M9 rule (peak plus 25 % of the size).
   - system_worker 12,288 → 9,316 (about 2.9 KiB).
   - io_worker 12,288 → 10,180 (about 2.1 KiB).
   - These marks come from one diagnostic run. The OTA, package and storage
     paths need their own marks first.
   - The stacks stay internal (Flash writes).
5. **Not proposed:**
   - lowering the 64 KiB budget;
   - moving audio DMA, the USB rings or the Flash-writing stacks to PSRAM;
   - weakening the crash or log buffers;
   - changing `SPIRAM_MALLOC_RESERVE_INTERNAL` (32 KiB). That pool counts as
     internal free and keeps DMA allocations possible. Shrinking it moves no
     memory.

Pending experiments before any change:
- LVGL peak use and the render cost from PSRAM. Accept if the frame time is
  within the display gates of [display-performance.md](display-performance.md).
- Stack marks on the OTA, package install and storage paths.
- `log_ring` writer contexts, from the source and a test with the log hook
  under load.

## 8. LVGL pool: peak use and a PSRAM placement experiment (2026-12-28)

User decision of 2026-12-28: measure first, then decide. Board 98:7C, no
debugger, USB power. Evidence: `trace-archive/heap-p1/lvmem/` and
`trace-archive/heap-p1/lvpool/` (local, not in Git).

**Peak use (verified, 0.3.213-lvmem, c77d65e with `ROUNDIE_HEAP_AUDIT`).**
Workload: the three watch faces selected twice, the seven installed
applications opened through the launcher twice (INJECTED selection, not
touch proof), and the full REP4 runner (64/64 PASS, its fault cases
included).
- TLSF pool usable size 61,540–63,652 B of `LV_MEM_SIZE` 65,536.
- Peak `max_used` **34,092 B** (during the REP4 runner's app UI steps);
  31,444 B below `LV_MEM_SIZE`. Largest free block at that moment 32,392 B,
  fragmentation at most 16 %.
- At boot the pool peaks at about 25 KB; the watch faces and launcher add
  about 6 KB.
- Limit of this evidence: the workload above, not every UI the platform
  allows; an application UI with many objects can use more.

**PSRAM placement experiment (verified, not committed).** The pool allocated
from PSRAM at `lv_init` (`LV_MEM_POOL_ALLOC` = `heap_caps_malloc(...,
MALLOC_CAP_SPIRAM)` through `LV_MEM_POOL_INCLUDE`; image 0.3.216-lvpsram,
otherwise the same tree and options as 0.3.213-lvmem).
- Static DIRAM 266,866 → 201,330 B (−65,536).
- Internal heap after boot 77,119 → 142,655 B; minimum after the workload
  39,892 → 105,428 B.
- GUI full-frame benchmark on the home face (`roundie_display.py bench
  200`, 5 runs per image, same session): handler mean 57.4–62.2 ms (PSRAM)
  against 57.7–62.1 ms (internal), period mean 60.3–70.0 ms against
  60.2–70.0 ms. No difference visible at this resolution; the runs are
  bimodal (about 60 and 70 ms) in both images.
- The launcher and face workload ran without error (14 app openings, 6
  face selections); no panic.

**Not measured (pending experiment).** GUI behaviour while Flash is being
written. A cache-disabled window blocks PSRAM access; a GUI path that runs
from IRAM (`main/lvgl_iram.lf`) and touches pool memory then waits too.
The attempt to run the benchmark during a package upload failed: the serial
port is exclusive, so the two host tools cannot run at once. Method needed:
a firmware-side GUI stall measurement (maximum `lv_timer_handler` time)
during a package install, both images. Acceptance criterion: no GUI stall
beyond what the internal-pool image shows in the same test.

**Flash-write GUI test: method and acceptance criterion (fixed 2026-12-28,
before any data).** Runner `tools/hardware_validation/run_gui_flash_stall.py`.
The firmware's own full-frame benchmark (`RP1 BENCH`) runs on the device
while the host writes Flash; the host reads the result after the write, so
the serial port is never shared.
- Images: 0.3.213-lvmem (pool internal) and 0.3.216-lvpsram (pool in PSRAM),
  same tree and options otherwise; alternated, two passes each.
- Per pass, three repetitions of: idle `BENCH 300`; `BENCH 1000` during an
  OTA upload of the running image to the other slot (erase and write of the
  whole slot, no activation); `BENCH 300` during a package upload and
  install (LittleFS writes), the package removed afterwards.
- Accept the PSRAM pool only if all of these hold:
  1. every benchmark completes all frames with 0 display errors, and the
     device log shows no panic, watchdog or reset in either image;
  2. during OTA and package writes, the PSRAM image's maximum frame period
     is at most 1.10 × the internal image's maximum in the same case;
  3. during those writes, the PSRAM image's mean frame period is at most
     1.10 × the internal image's mean in the same case;
  4. the OTA upload and the package install succeed in both images.
- If any check fails, the pool stays internal and the data goes back to the
  user.

**Options (decision open).**
- Pool in PSRAM: +64 KiB internal, covers the 30 KiB target alone;
  depends on the Flash-write test above.
- Pool 64 → 48 KiB internal: +16 KiB, peak margin 14 KB (about 40 %);
  needs another 14 KiB from proposals 2–4.

**Result (2026-12-29): FAIL, the pool stays internal.** Run with
0.3.218-lvmem and 0.3.219-lvpsram (the images named above had been lost
with the scratch directory; rebuilt from `eabi` 5296bed, the PSRAM one
with 2ac96d2 applied, same options, heap audit on in both). Method and
criterion unchanged; the OTA case uploads the other image's binary.
Evidence: `trace-archive/heap-p1/flash-stall/report.json` (gitignored).
A first start was stopped after one pass because the runner left the
finished OTA session in READY, which refused the next upload and the
package install; the runner now aborts that session after each OTA case
(`flash-stall-abort1`, not evaluated).

| Case | Internal max / mean (µs) | PSRAM max / mean (µs) | Max ratio | Mean ratio |
|------|--------------------------|-----------------------|-----------|------------|
| idle | 73,500 / 64,809 | 73,750 / 67,264 | 1.003 | 1.038 |
| OTA write | 707,459 / 93,047 | 834,020 / 92,769 | **1.179** | 0.997 |
| package install | 91,470 / 65,330 | 92,233 / 68,486 | 1.008 | 1.048 |

Checks 1, 3 and 4 hold (all frames, 0 display errors, no panic, watchdog
or unplanned reset; every upload and install succeeded). Check 2 fails in
the OTA case. The OTA maxima vary widely between repetitions (internal
527–707 ms, PSRAM 545–834 ms), so a single frame decides the ratio; under
the recorded criterion that is still a failure, and the PSRAM pool is not
merged. Branch `lvgl-psram-pool` keeps the implementation.

**Pool 48 KiB internal: applied (2026-12-29).** `CONFIG_LV_MEM_SIZE_KILOBYTES=48`
in `sdkconfig.defaults` (all boards and profiles; the desktop `lv_conf.h`
follows), guarded by `tests/test_lvgl_pool.py`: one setting, usable pool at
least 1.25 × the measured peak after the TLSF overhead (a 40 KiB pool fails
it), desktop equal to firmware.
- Need, measured first (0.3.218, `eabi` 5296bed, heap audit, full REP4
  suite 64/64 PASS): minimum internal free **60,028 B** under the workload,
  5,508 B below 65,536; the boot alone reached 63,920 B.
  `trace-archive/heap-p1/importlazy/`.
- Builds: six firmware variants, 0 warnings; 1.85B `rep` static DIRAM
  246,690 → 230,306 B. Host group 355 pass, 0 fail, 1 skip.
- Device smoke (0.3.221-lv48, same tree plus this change, heap audit, full
  REP4 suite 64/64 PASS, its fault boots included;
  `trace-archive/heap-p1/lv48/`): minimum internal free **76,540 B**
  (≥ 65,536, 11,004 B margin) in the suite's boot, 80,176–80,304 B in the
  other normal boots; LVGL pool usable 45,128–45,340 B, peak `max_used`
  **34,068 B** (75 %), smallest largest-free-block 16,024 B, fragmentation
  at most 21 %; no allocation failure or assert in the log.
- Not covered: the watch-face and launcher part of the section 8 workload
  (its peak was in the REP4 runner) and application UIs heavier than the
  test applications. LVGL asserts on a failed allocation
  (`LV_USE_ASSERT_MALLOC`), so an exhausted pool stops the firmware rather
  than corrupting it.
- Observation, not investigated: in every boot the minimum-ever metric is
  about 32 KiB below the free heap already when `app_main` starts (t ≈
  0.05 s: minimum 157,004, free 189,035), before any Roundie code runs.
  The M9 figures carry the same offset (M9: 155,455 free after boot, minimum
  122,240), so the comparison stands; its source (an IDF start-up
  allocation is the working hypothesis) would show how much of the margin is
  real.

## 9. Global memory model (2026-12-30, order accepted by the owner)

Basis: `eabi` c46a268; maps built from it (1.85B, `rep` and `rep-nodev`,
ESP-IDF v6.1); N0 ([n0-wifi-memory.md](n0-wifi-memory.md)); the ten minute
campaign ([roadmap.md](roadmap.md)). Labels: **M** measured on the board,
**B** read from a build or the source, **E** estimate. No new board run.

Rule (owner, 2026-12-30): a service may exist logically all the time without
owning all of its resources all the time. Existing mechanisms are used; no new
resource manager.

### 9.1 Where internal RAM goes

Static DIRAM (B), of 341,760 B:

| Image | Static DIRAM | Difference |
|---|---|---|
| `rep` | 234,930 | |
| `rep-nodev` | 205,630 | -29,300 |
| N0 spike variant 1, `rep` | 252,474 | +17,544 |
| N0 variant 2 (`d297ff8`), `rep` | 205,242 | -29,688 |
| N0 variant 2, `rep-nodev` | 192,734 | -42,196 |

Variant 2 moves development buffers that `rep-nodev` does not have, so the two
savings do not add: with variant 2, `rep-nodev` is 12,508 B below `rep`, not
29,300 B.

In `rep-nodev` (B): `.bss` 117,888, code `.text` 64,675, `.data` 23,067.
Largest data: LVGL pool 49,152, traces 8,448, `core4` 6,248, `log_ring`
5,388. Largest code: `spi_flash` 10,101, `esp_hw_support` 8,371, FreeRTOS
5,234, `hal_mspi` 4,993, heap 4,827.

| Internal RAM owner | Size | Lifetime | Why internal |
|---|---|---|---|
| LVGL pool | 49,152 (B) | permanent | nothing requires it; GUI task only |
| LVGL draw buffers 2 x 14,400 | about 29.9 K (M) | permanent | SPI DMA |
| Worker stacks, USB rings | about 32.3 K (M) | permanent | Flash writes, ISR |
| Audio: I2S DMA (12 x 992), two task stacks (7 KiB), codec, static PCM buffers | about 25.6 K (M) | boot, permanent | DMA; the rest is not bound |
| Wi-Fi netif and event loop | 8.2 K (M) | from first use, kept | |
| Wi-Fi driver | 50.6 K, variant 1 (M) | while the radio is on | |
| TLS request | 5.6..10 K (M) | per request | |
| App SDK heap | at most 4,096 per instance (B) | per instance | nothing requires it |

Not internal: ELF image and its input buffer, executor stack (64 KiB + 64 KiB
guard), draw frames, UI canvases, audio rings, TLS and Wi-Fi heap. Lowest free
PSRAM seen with Wi-Fi: 6,167,504 B (M).

DMA-capable memory and the largest block: the largest internal block fell to
8,192 B under TLS (M, variant 1). After step 2, with HTTPS and REP4 (M,
2026-12-30): largest block at least 59,392 B (also for DMA), lowest DMA-capable
free 120,431 B.

### 9.2 Scenarios

| Scenario | Minimum internal free | Source |
|---|---|---|
| All services except network, 10 min | 75,216 | M, 0.3.254 |
| REP4 suite | 76,540 | M, section 8 |
| Spike image, before Wi-Fi (boot low) | 55,168 | M |
| Wi-Fi scan, partial REP4 | 23,664 | M |
| Wi-Fi + HTTPS, partial REP4 | 14,648 | M |
| Step 1 `rep`, idle at 60 s | 118,896 | M, [memory-series.md](memory-series.md) |
| Variant 2, scan only, full REP4 | 56,976 | M |
| Step 1 + Wi-Fi scan / with REP4 (N1) | 60,552 / lowest free 89,007 | M |
| Step 2 `rep`, idle at 60 s / after REP4 | 171,532 / 171,248 (free 204,891) | M |
| Step 2 + Wi-Fi scan + full REP4 | 102,660 (lowest free 137,991) | M |
| Step 2 + Wi-Fi + HTTPS + full REP4, `rep` | **96,140** (lowest free 128,171) | M, [memory-series.md](memory-series.md) |
| Step 2 + Wi-Fi + HTTPS idle, `rep-nodev` | 115,872 (lowest free 147,903) | M |
| Alarm or sound during HTTPS, OTA with network, USB storage with Wi-Fi | unknown | not measured |

The boot-time minimum is an aggregate of per-region minima and need not have
occurred at one instant. The gate stays `boot_min >= 65536`; scenario minima
(`heap_caps_monitor_local_minimum_free_size_start`) are reported beside it.

In both partial REP4 runs applications were refused at launch. Likely cause
(B, not verified on the board): `roundie_elf_loader_reserve` requires 49,152 B
internal free, although the image goes to PSRAM and the app heap quota is
4 KiB.

### 9.3 Reserve

Proposed, from measurements: in the worst measured scenario the minimum is at
least 64 KiB plus the cost of the largest optional subsystem measured so far
(Wi-Fi with netif, about 59 K), so another subsystem of that size fits. That is
about 124 K. To be confirmed by the owner; it does not replace the 64 KiB gate.

### 9.4 Order of work

One step at a time, each with its own baseline and revert.

| # | Step | Internal gain in the worst case | Risk | Depends on |
|---|---|---|---|---|
| 0 | Baselines of normal `rep` and `rep-nodev`; variant 2 with scan, then with HTTPS | none, decides the rest | none | board; hotspot for HTTPS |
| 1 | Adopt variant 2 in `eabi`; derive the loader reserve from real need; SDK heap to PSRAM with quota and no internal fallback | about 50..58 K over variant 1 (E); SDK heap at most 4 K, but frees the quota to grow | slower paths reading PSRAM; valid only with XIP; dispatch and GUI gates rerun | 0 |
| 2 | LVGL pool to PSRAM, with a GUI policy during OTA | +48 K (B) | GUI timing | owner approves the OTA requirement before the run |
| 3 | Move code out of internal RAM where XIP keeps the cache on (heap, ringbuf, SPI, HAL options) | 10..20 K (E) | a cache-disabled or ISR path | 1; OTA and fault tests |
| 4 | Audio allocated only while used (microphone side and buffers built, [audio.md](audio.md); speaker DMA kept for alarms) | 0 when sound and HTTPS overlap; 12..25 K otherwise (E) | start latency, alarm must not fail, amplifier click, teardown | 0 |
| 5 | Release the ELF input after relocation; worker stacks | PSRAM only; about 5 K (E) | small | stack marks on OTA paths |

**Correction (2026-12-30, measured).** The estimate of 65..73 K for variant 2
was too high: the scan alone, with REP4, reached 56,976 B, under the gate. On
step 1 the decomposition is: spike image -16.4 K, netif -6.8 K, Wi-Fi start and
scan -35.1 K, REP4 -3.6 K. Lowest simultaneous free memory was 92.6 K (89.0 K
with REP4); `boot_min` is lower because it adds per-region lows from different
moments. Both are reported; the gate stays on `boot_min`.

Worst measured case after step 2, HTTPS included: `boot_min` 96,140 B, 30,604 B
over the gate; step 3 is dropped. The proposed reserve (9.3, about 124 K) is
not reached.

Step 2 as built: the 48 KiB LVGL pool is allocated in PSRAM with XIP
(`main/lvgl_pool`), static DIRAM 187,762 -> 139,010 B (build). During OTA
receive, verify and activation the screen shows one static view and nothing is
redrawn (`main/update_screen.c`). The GUI benchmark cannot complete frames
while that view is shown.

**Step 2 measured (2026-12-30, [memory-series.md](memory-series.md)):** REP4
64/64, OTA to VALID and an interrupted upload passed, GUI benchmark outside OTA
within the 1.10 limit. The look of the update view is **PENDING** (needs eyes).
HTTPS was measured later on the same day (table in 9.2).

**REP4 63/64 with the network spike (from the saved logs):** the failed check,
`diag memory stable across cycles`, compares free memory when each of ten
instances starts, limit 2,048 B. The spike keeps switching Wi-Fi on and off, so
the instances start in different states: internal free about 175.1 K with the
driver released, 142.3 K with it started, 136.4 K with TLS open (PSRAM differs
likewise). Within one state the internal figure differs by at most 60 B. After
each release free internal memory returns to the same level for the whole run
(13 releases over 380 s, 175,031..175,107 B, apart from one reading taken at
170,607 B and recovered at the next); about 0.3 K is retained once after the
first start. The same check passes without the spike. Not a leak; the criterion
is unchanged, so the run stays 63/64.

**The 33,215 B start-up "dip" is not an allocation (source, IDF fff9895c; not
yet shown on a board).** `main_task` calls `heap_caps_enable_nonos_stack_heaps`,
which ends the start-up state, and only then
`esp_psram_extram_reserve_dma_pool` adds the 32 KiB
`SPIRAM_MALLOC_RESERVE_INTERNAL` pool as a heap region.
`heap_caps_add_region_with_caps` sets the minimum of a region added after
start-up to 0, so the pool never counts in `boot_min`: about 32 K of the gap is
accounting, about 1.2 K is real. The same offset is in every `boot_min` above
and in the M9 figures. Nothing can be reclaimed there. The gate and its
definition are unchanged; lowering the reserve only to raise the figure would
free no memory and is not proposed. Check: `heap_caps_print_heap_info` at the
start of `app_main`, without the window monitor, should show `min_free 0` for
that region.

**Face selection refused after REP4 (source):** the fault steps end in Safe
Mode, and the one normal trial after it starts the face store with
`fallback_only` (`io_worker.c`, `boot_status.trial`). It is an intended block,
not a held resource or fragmentation, and it lasts until the next restart even
after the trial is stable.

**Step 3: tried and dropped (2026-12-30).** 1d5cefd (heap, SPI master ISR and
ring buffer ISR functions out of internal RAM) passed REP4, OTA, motion and
audio but failed the GUI benchmark: mean frame period 1.137 of step 2 idle and
1.130 during a package install, limit 1.10
([memory-series.md](memory-series.md)). Reverted. Static DIRAM of 1.85B `rep`
per option, built from step 2 (139,010 B):

| Option alone | Saves |
|---|---|
| SPI master ISR out of IRAM | 7,780 B |
| ring buffer ISR functions | 2,612 B |
| heap functions (only possible with the SPI ISR out) | about 7,392 B (difference of the builds) |

The suspect is the SPI master ISR: it runs for every LCD transaction, while
the heap and ring buffer functions are not on the frame path (LVGL has its own
pool). This is an inference from the source, not measured. Without it only the
ring buffer option remains, 2.6 K, not worth a change. If the 15 K are wanted
again, one image with only the SPI option tells whether the heap option can
return.

Step 2 and the record of section 8: the PSRAM pool failed only criterion 2
(maximum frame during OTA 834 ms against 707 ms, ratio 1.18 > 1.10); no crash
or display error. The criterion is not changed afterwards. A new run is valid
only against a product requirement approved first, proposed: during a firmware
update the screen shows a static update view, and the frame-time gate applies
outside updates.

**Accepted (owner, 2026-12-30):** that requirement, and the order above with
the LVGL pool before audio. The static view is part of step 2 and is not built
yet.

**Step 1, in progress:** the cold buffers of variant 2 (`main/psram_cold.lf`,
`ROUNDIE_COLD_BSS`) and the SDK heap are in PSRAM. Open: the Wi-Fi options of
variant 2 arrive with the network code; the loader reserve waits for the
measured internal use of a launch; the SDK heap quota stays 4 KiB. PSRAM
atomics need the IDF workaround (on by default for the firmware); application
globals were already in PSRAM.

### 9.5 Related findings (from the source, not run on a board)

- **Light sleep and applications outside Home:** they do not block sleep.
  `roundie_launcher_park_home` ends any foreground application first
  (`launcher.c`, M8-B). Sleep is blocked by audio, an
  inhibitor or OTA. The application is not restored after wake. Light sleep
  keeps RAM, so pausing instead of unloading is possible, with a suspend
  event in the ABI.
- **ELF input buffer:** PSRAM, freed as soon as the load returns (`executor.c`).
- **Legacy:** ABI 1-3 code is removed (232e859). Left: the `legacy` Flash
  profile (still the CMake default and built by CI), the ABI 3 data adoption,
  the widget bridge under `ui4`, and status fields that are always 0. Removing
  them gives little internal RAM.
