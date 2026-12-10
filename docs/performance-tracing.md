# Performance tracing and the E5a cross-core audit

This document covers the diagnostic tracing build, how to measure with it,
and what the E5a audit found (roadmap E5a, device-services.md §12.9). Keep it
up to date: future performance-regression runs repeat the method below and
compare against the tables here.

Labels: **fact** (measured: version, method, result), **decision**,
**hypothesis** (unverified), **pending**.

## 1. Builds

| Build | How | What it contains |
|---|---|---|
| production | `idf.py -B build-… -DROUNDIE_PROFILE=rep` | `roundie_trace.h` macros expand to `((void)0)`; no SystemView, no calibration task |
| calibrate | add `-DROUNDIE_CALIBRATE=ON` | production plus the `trace_cal` task (`tools/trace/calibrate`) |
| trace | add `-DROUNDIE_TRACE=ON -DSDKCONFIG=build-trace/sdkconfig` | `sdkconfig.trace.defaults`, `espressif/esp_sysview` 1.1.2 (`dependencies.trace.lock`), `tools/trace/component`, `ROUNDIE_TRACE=1`, the calibration task |

**Fact (0.3.139-eabi, objdump):** with the marks added, executor.c,
manager.c, motion4.c and main.c compile to identical code in a production
build. SystemView is not linked into production images.

Marks (`components/roundie_platform/include/roundie_trace.h`) are SystemView
user start/stop events: 1 step (`roundie_elf_step`), 2 callback
(`lifecycle4.on_event`), 3 motion_lock (the sampler's critical section in
`motion4_update`), 4 motion_read (`roundie_board_motion_read`), 5 calibrate.

`sdkconfig.trace.defaults` sets `CONFIG_SEGGER_SYSVIEW_BUF_WAIT_TMO=0`: a full
target buffer drops events and records an overflow instead of waiting. The
trace build also silences app_trace's own error print (root CMakeLists.txt),
which otherwise lands in the serial protocol (a corrupted package upload,
0.3.143-trace).

## 2. Capture and analysis

OpenOCD on the board by its USB serial number (never another attached board):

```bash
openocd -c "adapter serial <serial>" -f board/esp32s3-builtin.cfg -c "telnet_port 4444" -c "gdb_port disabled"
```

Capture: `esp sysview start file://NAME_0.svdat file://NAME_1.svdat` over the
OpenOCD telnet port, run the workload, `esp sysview stop`. Workloads come
from `tools/hardware_validation/run_rep4_diag.py`:

- `--only bench --bench-seconds 20`: `rep4_bench` (examples/rep4_diag_elf/bench.c),
  an application whose callbacks return at once, with a 50 ms core timer (the
  runtime minimum) and an accelerometer subscription at the shortest period.
  It measures the dispatcher alone, apart from any diagnostic application.
- `--only motion --cycles 1`: the motion diagnostic application.

Parse and summarize:

```bash
tools/trace/parse.py -w 0 -j -b roundie_rep.elf file://NAME_0.svdat file://NAME_1.svdat > NAME.json
tools/trace/analyze.py NAME.json --loaded --json NAME_summary.json
```

`parse.py` is IDF's `sysviewtrace_proc.py`, tolerant of task descriptions
lost to an overflow. `analyze.py` reports mark durations; wake latency per
giver of the executor's semaphore (made ready vs already ready); ready to
running per source of readiness; dispatch (executor running to callback,
callback end to step end); overflows. Every interval that spans an overflow
is discarded. `--loaded` restricts to the first-to-last callback window,
when an application is loaded.

Without a trace, the runtime's own counters (application report fields
`latency_mean_us`, `latency_max_us`, `callback_max_us`) are measured on
calibrate builds, which have the production configuration.

## 3. Instrumentation overhead

Calibration task, core 0, priority 1, cycle counter at 160 MHz, minimum of
100 runs (fact, 1.85B):

| | production (0.3.145/0.3.147-cal) | trace build, not recording (0.3.143/0.3.144) |
|---|---|---|
| empty mark pair | 1 | 2406–2412 |
| semaphore give, no waiter | 339 | 1575–1579 |
| `roundie_lock`/`unlock` | 180 | 180 |
| `esp_timer_get_time` | 152 | 152–170 |
| `esp_timer` start_once + stop | 1494 | – |
| wake of a blocked task, same core, tick timeout | 2406 (15.0 µs) | – |
| same, blocked behind an armed esp_timer, stopped on wake | 3120 (19.5 µs) | – |

In trace timestamps an empty mark pair spans about 5 µs, so the callback
mark of `rep4_bench` (median 6 µs) leaves about 1 µs for an empty native
callback (estimate).

Effect on the motion diagnostic (sample to callback, `latency_mean_us`/
`latency_max_us`): production 134/233 µs (0.3.145-cal), trace build not
recording 252/416 µs (0.3.143-trace-before), recording with
`BUF_WAIT_TMO=0` mean 462 µs and maximum 166 ms (the start of a capture
halts both cores; overflows). **Fact:** with the default
`BUF_WAIT_TMO=500` every event write could wait 500 µs with interrupts
disabled (SEGGER_RTT_esp.c) on a link that saturates at about 40 KiB/s:
both cores went silent for 60–700 ms, motion `latency_max` 347 ms and
`interval_max` 628 ms (0.3.142-trace). Trace numbers are therefore relative:
compare a trace only with a trace of the same build type.

## 4. Root cause of the cross-core delay

**Fact (source and trace).** Only core 0 counts ticks (IDF
`port_systick.c`: core 0 calls `xTaskIncrementTick`, core 1
`xTaskIncrementTickOtherCores`). A tick timeout of a task pinned to core 1
makes it ready on core 0 without an inter-processor interrupt; core 1 runs it
at its own next tick, whose SysTick is offset by half a period. The
Application Executor (core 1) ran a median 4991–4994 µs after such a
readiness (100 Hz). During that ready-but-not-running interval a give finds
it ready, not blocked, so the give does not interrupt core 1 either: posts
from core 0 waited a median 2.5–3 ms. A give to a task blocked on core 1
does interrupt core 1 (FROM_CPU_INTR1): io_worker to executor median 59 µs.

This explains the 3.4 ms of §12.9 (sampler on core 0, 0.3.130), and why
pinning the sampler to core 1 (0.3.139) hid it: both cores then see the
executor's wake at the same tick. Neither the tick rate nor the CPU clock was
changed.

Rejected: a core-0 tick hook that sends a yield interrupt to core 1. IDF
runs tick hooks before `xTaskIncrementTick` (`port_systick.c:200, 209`), so
the interrupt could reach core 1 before the task is ready.

## 5. Critical sections

**Fact (code audit and host test).** power, display and motion called
`roundie_elf_sub_post` / `op_finish` (a semaphore give) and motion called
the sampler's `demand_changed` (a task notification) inside a
`roundie_lock` critical section, against the IDF rule of no FreeRTOS calls
in a critical section (freertos_idf.rst). The launcher
(`uxTaskGetStackHighWaterMark`) and the UI bridge
(`xTaskGetCurrentTaskHandle`) did the same. Fixed: `_deferred` variants of
post and finish return whether to wake; the wake follows the unlock. Host
mocks now count the critical-section depth and assert it is zero in
`xSemaphoreGive` and `demand_changed`; mutation check: reverting each of the
eight call sites but one is caught (the remaining one, power's cancelled
lease finish, is not reached by the host test). Other services: clean;
bounded `snprintf` under locks (manager.c, store.c, power_manager.c) left as
is.

Measured: the sampler's critical section (motion_lock mark, trace) median
40–41 µs before, 24 µs after.

## 6. Executor wait (decision)

Three variants measured, production configuration, motion diagnostic,
`latency_mean_us`/`latency_max_us`, two runs each:

| Image | Wait | latency mean / max |
|---|---|---|
| 0.3.145-cal-before | tick timeout | 134/234, 133/229 |
| 0.3.146-cal | esp_timer for every wait while loaded | 162/236, 158/203 |
| 0.3.148-cal-notimer | tick timeout, critical-section fixes | 128/237, 128/238 |
| 0.3.149-cal | esp_timer only for deadlines below 10 ms (adopted) | 132/220, 132/237 |
| 0.3.151-eabi | production image of the same code | 128/212 |

With an esp_timer for every wait, no executor readiness came from a tick
while an application was loaded (trace, 0.3.144: 0 vs 61/s before, each
waiting about 5 ms); a deadline wake ran 27 µs after the timer's give. But
every motion event cost 30 µs more (`rep4_bench` `latency_max_us` 129/128
→ 163/166), of which the calibration attributes only
4.5 µs to the timer itself. **Hypothesis:** the rest are cache and stack
effects in the executor (the trace shows 50 µs more from running to the
callback, and the assist-debug stack monitor's spurious hits rose from
168–237/s to 238–312/s); not verified.

**Decision:** the esp_timer times only an application deadline shorter than
the idle hint (10 ms), to the microsecond instead of whole ticks; every other
wait keeps the tick timeout. Cost: a post from core 0 that arrives while the
executor sits in a tick-timeout limbo still waits up to half a tick; with
the sampler on core 1, this affected about 2 % of motion samples (median
0.3 ms, trace 0.3.143).

Result of the decision (fact, 1.85B): production `rep4_bench`
`latency_max_us` 129/128 µs (0.3.145) → 107/100 µs (0.3.149); motion as
before. Trace 0.3.150-trace, loaded window: `rep4_bench`'s timer deadlines
(208) wake the executor through the esp_timer, ready to running median
26 µs (p99 35) instead of the tick's 4991 µs; executor running to callback
median 79 µs (0.3.143: 77, 0.3.144 with the timer on every wait: 127);
callback end to step end 25 µs; motion_lock 23 µs. Idle waits still end at
ticks (ready by SysTick median 4991 µs), as decided.

## 7. Observations, not fixed

- io_worker polls every 10 ms (main/io_worker.c) with four mutex operations
  per pass: the largest single source of trace events (402/s). Fixed in E5b
  (§9).
- The assist-debug stack monitor fires spuriously 170–310 times a second
  while an application runs (each hit is counted and ignored, M9.1).
- `HEALTH` (main/recovery_diagnostics.c) builds its reply in 1024 bytes and
  sends nothing when longer numbers overflow it (seen after a motion run on
  0.3.145-cal). Fixed in E5b (§9.5).

## 8. Kept data

Summaries of every capture above are in `tools/trace/baselines/` (analyzer
output, `--loaded`; the E5b idle captures are `tools/trace/idle.py` output). Raw captures and their ELFs are kept outside Git in
`trace-archive/` (ignored).

## 9. E5b: idle discipline

Roadmap E5b; architecture-conformance §13 P1–P6, P9. Principle: a system
task works only in response to a real event or a real deadline.

### 9.1 Changes (fact: source)

| # | Task | Before | After |
|---|---|---|---|
| P1 | GUI (`main`) | sleeps at most 10 ms, polls the UI FIFO and the power mailbox | sleeps until LVGL's next timer, at most `GUI_POLL_MS` (33 ms), on a binary semaphore given by the UI bridge (create, update, destroy, transition, inject), the launcher (status change) and the power manager (screen request, battery alert, message) |
| P2 | `system_worker` | non-blocking serial read every 10 ms | `select()` on the USB serial fd and an `eventfd` the power manager writes; timeout = next deadline (5 s sensor sample) capped by a 1 s heartbeat; 10 ms only while the boot check, an OTA transfer, a deferred Safe Mode restart or a power command/sleep is in progress |
| P3 | `io_worker` | 10 ms poll | task notification from every producer (queue send, `storage4` submit, executor unload, launcher, watch face store, storage import request/cancel/decision); 1 s heartbeat; 10 ms steps only while an import runs |
| P4 | executor | wakes every tick, also UNLOADED | no deadline (`ROUNDIE_ELF_WAIT_NONE`) while nothing is loaded and no control is pending; woken by submit/kick |
| P6 | executor | TWDT add + delete on every step | subscribed while a step runs and kept for `WATCH_KEEP_US` (TWDT/4) afterwards; reset instead of re-add |

The wake hooks are function pointers registered at start (`_Atomic` or read
under the owner's lock) and called after the lock is released.

**Pitfall (fact, 0.3.171):** the GUI task's notification index 0 belongs to
the LCD DMA flush-done ISR (`CONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=1`).
A first P1 version woke the GUI with `xTaskNotifyGive`; a wake consumed a
flush completion, the flush wait timed out ("LCD transfer completion
timeout") and BootGuard entered Safe Mode (core / boot loop). The wake is
therefore a binary semaphore (0.3.172). Rule: a task notification may be
used as a wake only by a task that owns no other notification user.

**Heartbeats kept (decision, E5b):** each covers work that has no wake
source yet:
- `system_worker` 1 s: its TWDT subscription, BootGuard ticks and persistence
  sync, the OTA claim release;
- `io_worker` 1 s: its TWDT subscription, the 10 s expiry of an interrupted
  transfer (packages, faces, RE1), a change of the admission policy;
- GUI 33 ms (`LV_DEF_REFR_PERIOD`): LVGL's indev read timer (touch is polled
  over I²C), the BOOT button, the power policy (screen timeout), the face and
  storage screens. Removing it needs event-mode LVGL input with touch and BOOT
  interrupts: not part of E5b.

### 9.2 E5a discrepancy (fact)

The review's P4 ("100 wakes/s on core 1") was from code reading; the E5a idle
capture (0.3.166, `i166`) showed no executor on core 1. Both were true: the
executor task is created lazily by the first launch. Before any application
started there was no task; after the first launch it woke every tick for the
rest of the boot, also UNLOADED (`wait_ticks(10000)` = 1 tick at HZ=100).
The idle captures were taken after boot without a launch.

### 9.3 P6 measurement (fact, 1.85B, instrumented build)

Per step before E5b: `esp_task_wdt_add` 11.2 µs + `esp_task_wdt_delete`
7.0 µs (IDF 6.1, `add_entry` calls `calloc`); `esp_task_wdt_reset` 2.3 µs.
With the kept subscription a step costs one reset. The guarantee is kept:
a callback that does not return within the TWDT timeout still triggers the
watchdog; an executor idle longer than `WATCH_KEEP_US` unsubscribes, so an
idle executor is never reported.

### 9.4 Before and after (fact, 1.85B)

Idle, screen on, no application, 18–19 s SystemView window
(`tools/trace/baselines/i166-idle-before.json`, `i173-idle-e5b.json`;
trace builds 0.3.166 and 0.3.173-e5bt, trace tasks excluded):

| | before (0.3.166) | after (0.3.173) |
|---|---|---|
| core 0 task runs/s | 243.1 | 50.3 |
| `system_worker` runs/s | 81.9 | 2.3 |
| `io_worker` runs/s | 79.9 + 0.3 (core 1) | 0.9 + 0.1 (core 1) |
| GUI (`main`) runs/s | 80.4 | 46.1 |
| `rep_executor` | not created | not created (P4 shown by code and host test) |
| core 0 busy (without trace tasks) | 16.9 % | 4.2 % |
| core 0 longest quiet span | 216 ms | 178 ms |

The busy share is the trace build's, inflated by SystemView; it compares
the two builds, not absolute production load. Idle quiet spans still end at
the 100 Hz SysTick (median about 9.4 ms on core 0, 10 ms on core 1):
tickless idle needs `CONFIG_PM_ENABLE`, which stays off (no automatic light
sleep, decision).

Production images, `run_rep4_diag.py --only bench --bench-seconds 20`
(base 0.3.167-base = ffa6621 vs 0.3.172-e5b):

| | base | E5b |
|---|---|---|
| `callback_max_us` | 323 | 299 |
| `latency_max_us` | 127 | 120 |
| events / ticks | 1399 / 400 | 1398 / 400 |
| over budget, coalesced, dropped | 0, 0, 0 | 0, 0, 0 |
| `load_us` | 19035 | 9470 |

Full REP4 runner (bench, motion, ui, audio out/in, storage, launcher):
0.3.169 (P3, P4, P6), 0.3.172 (P1–P4, P6) and 0.3.174 (with §9.5) each
64 PASS, 0 FAIL. Since 0.3.172 booted: no "LCD transfer completion timeout";
the only resets are the runner's deliberate fault steps; the board ends on
0.3.174, VALID, not in Safe Mode.

**Pending:** current draw (no meter, M8-B §9). Wake count is a proxy only;
with the tick still running the saving is unmeasured.

### 9.5 HEALTH reply (fact)

The STATUS record with HEALTH measured 1016 of 1024 bytes on 0.3.172; with
every field at its widest (63-byte `fault_app`, 32-byte version, 16-byte
labels, 10-digit counters) it is about 1370 bytes, and the whole reply was
dropped. The buffer is 1536 bytes (static, system worker only), below the
2048-byte USB serial TX ring. Host test `test_boot_guard` fills every field
to its width; with 1024 bytes it fails (mutation checked).

### 9.5a Tests of the wakes (fact: host)

- `test_elf`: the executor's wait hint is `ROUNDIE_ELF_WAIT_NONE` when
  suspended or unloaded, a UI error wakes the executor, and every accepted
  `storage4` write wakes io_worker. Mutation: removing the `storage4` wake
  fails the test.
- `test_boot_guard`: HEALTH at full field width (mutation: 1024 bytes fails).
- Not host-tested: the GUI, `system_worker` and power-manager wakes (they
  live in `main/`, which has no host harness). A missing wake there only adds
  latency up to the 33 ms GUI cap or the 1 s heartbeat; it cannot lose work.
  The board runner covers them functionally (ui, launcher, power steps),
  not their latency.

### 9.6 Analysed, not changed

**P5, batch yield (analysis).** A batch that used its budget yields with
`vTaskDelay(1)` (`executor.c`), which ends at core 1's next tick: 14.8 ms per
yield and 37 % of a flood (F5, measured earlier). Options:
- `taskYIELD()`: runs only equal priority; tasks below the executor
  (priority 2: IDLE1, its TWDT feed) still starve. Rejected alone.
- an esp_timer one-shot of about 1 ms plus a semaphore wait: lower
  priorities run, the yield ends at the deadline instead of the tick. The
  §6 measurement showed an esp_timer costs 4.5 µs but 30 µs per event in
  executor cache effects (hypothesis); it would apply only to saturated
  batches.
- a larger budget: fewer yields, longer GUI and worker latency.
Recommendation: the esp_timer yield, measured with `rep4_bench` flood and
the motion diagnostic, in F5. Not in E5b.

**P9, storage quota scan (analysis).** Each write rescans the application's
directory to enforce its quota (9.3 ms per file, round trips 330–420 ms,
F8). A RAM usage cache per application (built at first use, adjusted on
write, truncate, remove and rename, dropped when storage mode or MTP
changes the files) removes the scan. It touches data integrity (a wrong
cache allows a quota overrun), so it needs its own fault-injection tests:
power loss mid-write, USB mass-storage changes, cache rebuild. Not in E5b.

### 9.7 Remaining issues

- **I²C / motion starvation (hypothesis).** On the P6 instrumented layout
  only, a QMI8658 NACK made the priority-4 motion task (core 1) busy-wait in
  the I²C driver and starve the priority-2 executor until the TWDT fired. Not
  reproduced on production images. Pending: fault-injected NACK, measure the
  executor gap.
- The GUI 33 ms poll (§9.1) remains, and so does the UI transition wait: the
  caller (an application UI transition, bounded at 1 s) polls for completion
  every 10 ms.
- Heartbeats of 1 s in `system_worker` and `io_worker`.
- Energy PENDING.
