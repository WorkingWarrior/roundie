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

OpenOCD on the board by its USB serial number (never another attached board),
under the board lock (docs/rep4-diag.md, "Board ownership"):

```bash
python3 tools/hw_lock.py run --port /dev/serial/by-id/<by-id name> --owner <session> -- \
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

Status after E5b.1 (§10): the GUI 33 ms poll, the 10 ms transition poll and
the 1 s heartbeats are resolved or justified there (§10.1, §10.3); the
QMI8658 NACK was fault-injected (§10.4). Energy remains PENDING.

## 10. E5b.1: completing idle discipline

### 10.1 Changes (fact: source)

| Area | Before (E5b) | After (E5b.1) |
|---|---|---|
| GUI wait | at most `GUI_POLL_MS` (33 ms): LVGL's touch read timer, BOOT and the power policy were polled | until a wake or the earliest real deadline: next LVGL timer, power policy (`roundie_power_gui_deadline`: screen timeout, BOOT debounce, pending actions, inhibitor expiry, power4 lease reap), face boundary, launcher, self-test, visible sensor labels; a wait over `GUI_WATCHDOG_WAIT_MS` (2 s) leaves the TWDT and rejoins it on wake |
| Touch | LVGL indev timer every 33 ms | touch IRQ (existing driver interrupt) and a BOOT any-edge GPIO interrupt call the board's `input_wake` hook (gives the GUI semaphore); the LVGL read timer runs only while a touch is in progress (IRQ pending or the driver still polling a held contact) and is paused one pass after release, so hold, drag and release keep the 33 ms read cadence |
| BOOT | sampled every pass | each edge wakes the GUI; the power policy's existing debounce runs on its own deadline |
| Boards without the interrupts | — | `roundie_board_set_input_wake` reports it; the GUI keeps `GUI_POLL_MS` (also for the storage screen, which has no wake) |
| Transition wait | the application's UI transition polled completion every 10 ms (bounded 1 s) | `roundie_ui_set_transition_wait(block, done)`: the caller blocks on its own binary semaphore, the GUI pump gives it when the transition finishes; the GUI wake semaphore and the LCD DMA notification stay separate |
| Spinners | the diagnostic screen's spinner (behind the face and launcher) and the launcher's spinner animated while hidden or off-screen; LVGL was due every ~33 ms | animations run only while the spinner is shown on the active screen (`LV_EVENT_SCREEN_LOADED`/`UNLOADED`) |
| GUI benchmark | relied on the poll for back-to-back frames | `BENCH` wakes the GUI and, while active, sets an immediate deadline (one tick apart, as before) |
| `system_worker` | 1 s heartbeat | 5 s once BootGuard is STABLE (TWDT 10 s); 1 s before; edges of the application admission policy now wake `io_worker` |
| `io_worker` | 1 s heartbeat | 1 s only while a transfer or lifecycle deadline can be pending (face status, upload, ELF busy); otherwise 5 s |
| Motion sampler | a failed read retried every period; a failed start was recorded as served, so the service stayed without samples | failed reads and failed starts back off 100 ms, doubling to 1 s; a demand change ends the wait; one log line per run |

### 10.2 Idle measurement (fact, 1.85B, trace build 0.3.179-e5b1t)

SystemView, no application, trace tasks excluded
(`tools/trace/baselines/i179-idle-e5b1-screen-on.json`, `-screen-off.json`):

| | E5b (0.3.173) screen on | E5b.1 screen on | E5b.1 screen off |
|---|---|---|---|
| core 0 task runs/s | 50.3 | 5.9 | 4.1 |
| GUI (`main`) runs/s | 46.1 | 2.4 | 0 (not scheduled in 18 s) |
| `system_worker` runs/s | 2.3 | 2.2 | 2.9 |
| `io_worker` runs/s | 0.9 + 0.1 | 0.2 | 0.2 |
| core 0 busy (without trace tasks) | 4.2 % | 0.62 % | 0.38 % |
| core 1 task runs/s | — | 0.0 | 0.0 |

The busy share is the instrumented build's. The remaining `system_worker`
runs are its sensor sampling and serial traffic of the capture itself
(hypothesis: not attributed per wake). Idle spans still end at the 100 Hz
SysTick; tickless idle needs `CONFIG_PM_ENABLE` (off, decision).

Capture note (fact): after a stopped capture, the next `esp sysview start`
can fail with "Invalid init seq" and record 0 bytes; a short throw-away
capture first avoids it.

### 10.3 Heartbeats (evaluation)

- **`system_worker` 5 s after STABLE (decision).** Its periodic work is the
  TWDT feed (timeout 10 s), BootGuard ticks, persistence sync and the OTA
  claim release; OTA timeouts are checked only in RECEIVING/READY, during
  which the worker runs at 10 ms. Every admission input (BootGuard stage, OTA
  phase and claim, storage mode) changes inside `system_worker` or at boot,
  so it detects the edge and wakes `io_worker`.
- **`io_worker` 5 s when idle (decision).** The 1 s heartbeat only served the
  10 s expiry of an interrupted transfer and lifecycle deadlines; it stays 1 s
  while one can be pending.
- **Watch face 1 s check (kept).** While the face is visible, `deliver_due`
  checks at most every second, capped by the face's next boundary; it stops
  with the screen.

### 10.4 QMI8658 NACK fault injection (fact, 1.85B)

Development-only `RS1 IMUNACK <ms>` (`CONFIG_ROUNDIE_DEV_ELF`) points the
IMU transfers at address 0x6A (refused if a device ACKs it), so every
transfer is NACKed for the given time. Run: motion diagnostic started, 30 s
injection 1 s later, then a clean motion cycle.

- Unfixed sampler (0.3.175-e5b1nack): the application timed out without
  samples; no TWDT, no reset, reclaim PASS.
- A failed `Motion start` during the injection left the service without
  samples for every later subscription with the same demand: the next clean
  cycle failed (0.3.175-e5b1, 2 PASS 1 FAIL). Fixed (0.3.177+): failed starts
  retry with the backoff. The clean cycle after an injection passes
  (0.3.178: 3 PASS, 0 FAIL).
- Cost of one failed read under NACK (measurement build 0.3.180-e5b1m,
  timed around `roundie_board_motion_read`): 234–482 µs (12 reads). IDF 6.1
  busy-waits after a NACK while the bus is busy (`i2c_master.c`), which for
  an address NACK ends at STOP. With the backoff the sampler spends at most
  0.5 % of core 1 on failed reads.
- No TWDT, reset or Safe Mode in any run; executor guard armed.

**Not covered (hypothesis).** The original P6 observation may have been a
bus held busy (SDA low), where each transfer busy-waits up to
`I2C_TIMEOUT_MS` (50 ms). The backoff bounds that case at 50 ms per 150 ms
for the first retry and about 5 % after that (from source, not measured).
The trace build cannot load the motion application (executable-memory
reserve), so the executor gap under NACK is not traced.

### 10.5 OTA and rollback (fact, 1.85B)

0.3.181-e5b1 (VALID) → armed `0.3.182-rollback-test`
(`CONFIG_ROUNDIE_OTA_TEST_UNCONFIRMED_RESET=y`, the only sdkconfig
difference): it logged "ARMED DEVELOPMENT TEST: reset before confirmation"
and reset; the bootloader returned to 0.3.181, VALID, other slot ABORTED,
BootGuard reason none, no Safe Mode. The next OTA, 0.3.183-e5b1, was written
to the ABORTED slot and confirmed VALID.

### 10.6 Regression (fact, 1.85B, 0.3.183-e5b1)

Production images, after the rollback test above:

| | E5b (0.3.172) | E5b.1 (0.3.183) |
|---|---|---|
| `rep4_bench` `callback_max_us` (20 s) | 299 | 311 |
| `rep4_bench` `latency_max_us` | 120 | 122 |
| events; over budget, coalesced, dropped | 1398; 0, 0, 0 | 1398; 0, 0, 0 |
| `load_us` | 9470 | 9240 |
| GUI full-frame benchmark (`roundie_display.py bench 120`) | — | 25.0 fps, frame max 43.4 ms |
| Full REP4 runner (default steps: diag cycles, faults 1–6, ack, early) | 64 PASS | 64 PASS, 0 FAIL |

Service suites (`--only power,display,motion,audio_out,audio_in`, 10 motion
cycles): 104 PASS, 1 FAIL. The failure: in one motion cycle a single sample
of the accelerometer-and-gyroscope phase arrived with
`REP_MOTION_GYRO_VALID` clear (`gyro-valid`); no I²C error was logged. A
repeat of 10 motion cycles passed (21 PASS, 0 FAIL). The flag comes from the
chip's GYRO_NEW status bit (`qmi8658_convert`), which E5b.1 does not touch;
no earlier record of this failure exists. Pending: its rate and cause.

25 fps is the known ceiling of a 33 ms LVGL period at 100 Hz. Since 0.3.183
booted: no "LCD transfer completion timeout", the only resets are the
runner's deliberate fault steps, and the board ends on 0.3.183, VALID, not
in Safe Mode. Host: 319 PASS, 1 skip; six firmware variants and desktop
build with 0 warnings.

### 10.7 Pending

- Physical touch hold, drag and release, and BOOT debounce on the board
  (need a person). The code keeps the read cadence during a touch; the power
  policy's debounce is host-tested (`tests/test_power.c`).
- Current draw (no meter).
- Rate and cause of the sporadic `gyro-valid` failure (§10.6).
- Diagnostic-screen spinner panic (hypothesis): on 0.3.174 after ~66 h, at a
  depleted battery (SOC 0, 2855 mV), a LoadProhibited in
  `lv_spinner` → `lv_arc_set_start_angle` → `get_selector_style_prop`. Cause
  unknown (undervoltage or a heap fault). The spinner no longer animates in
  the background, which removes this path while idle but does not explain
  it. Pending: a soak on USB power.

### 10.8 Dispatch regression gate (PROPOSAL, pending user acceptance)

Status: proposal of 2026-12-17, written on the user's instruction of the same
day. It replaces nothing until the user accepts it; until then the E5b.2 gate
in roadmap.md stays as written and OPEN.

Why: the current relative criterion compares the maximum of one 20 s
`rep4_bench` run against one baseline run (311 µs). That figure is not
reproducible: the E5b.1 baseline image itself exceeds 311 µs in 15 of 18
runs, and the first run after a boot is higher than the later ones
(progress.md, dispatch A/B of 2026-12-16).

**Absolute requirements (unchanged, every run, both phases).** 0 callbacks
over the callback budget (`CONFIG_ROUNDIE_REP4_CALLBACK_BUDGET_US`) and 0
dropped events (the E5b.2 gate's "0 przekroczeń, 0 zgubionych"), and the
runner's existing `bench run` check (UNLOADED, no error, no allocation or
operation left). Coalesced events are reported. One violation in any run fails the
gate, whatever the statistics say.

**Conditions.** Baseline: the last accepted image, rebuilt from its commit
with the candidate's toolchain and production configuration. Candidate: the
image under test. Both on the same board, without a debugger, the same
`rep4_bench` ELF, the board otherwise idle (no soak, no other HIL client),
the same power source; battery level, USB state and board temperature (if
available) are recorded per boot. Both images sit in the two OTA slots and
boots alternate between them (B, C, B, C, ...), so drift affects both alike.

**Protocol (fixed before any candidate data).** 10 boots per image. After each
boot: wait for the registry (`allowed` 1), then 30 s, then 4 runs of 20 s.
Run 1 is the **cold start** sample; runs 2–4 are **steady state**, reduced to
one value per boot (their median) because runs of one boot are not
independent. Metrics: `callback_max_us`, `latency_max_us`,
`latency_mean_us`. Units of analysis per image and phase: 10 values.

**Decision per metric and phase.** Shift = Hodges–Lehmann estimate of
candidate minus baseline, with its exact one-sided 95 % confidence bound
(Mann–Whitney). Margin δ = 10 % of the baseline median of the same metric and
phase.
- PASS: the upper bound ≤ δ (no regression larger than δ, demonstrated).
- FAIL: the lower bound > 0 and the estimate > δ (regression demonstrated).
- otherwise INCONCLUSIVE: the gate is not met; one repeat of the whole
  protocol is allowed, after which the result stands.

The gate passes only if every metric passes in both phases and every
absolute requirement holds. The single-run maxima and the full per-run table
are reported, never used as the criterion.

**How δ and n were fixed.** δ = 10 % is set a priori as the smallest dispatch
cost change treated as practically relevant; it is not derived from the
candidate results. The 2026-12-16 A/B (SD about 22–27 µs per run) was used
only to check that 10 boots give the confidence bound enough resolution: for
steady state the expected half-width is about 12 µs, for cold start about
23 µs, both below δ (about 31 µs at 311). If a later baseline shows a larger
spread, n grows; δ does not change without a user decision.

**Not covered.** Per-callback distributions (P95–P99.9) need SystemView
captures; this gate uses the runtime's counters only. The GUI benchmark keeps
its own criterion.

Status of 10.8: superseded by 10.9 on the user's instruction of 2026-12-17
(12:33Z: per-callback distributions, tail percentiles, boots as dependent
units, a tolerance from the runtime's requirements). Kept for the record.

### 10.9 Dispatch regression gate v2 (decision: accepted 2026-12-28)

Status: proposed 2026-12-18; **accepted by the user on 2026-12-28 as
written**, including the three *decision* allocations, the 140 events/s
assumption and the diagnostic histogram option. It replaces the relative
dispatch criterion of the E5b.2 gate (roadmap.md); the absolute requirements
stay. The gate is OPEN until the protocol below has been run.

**What is measured.** rep4_bench (examples/rep4_diag_elf/bench.c): an empty
callback driven by a 50 ms core timer and the motion stream. Two quantities
per event, both taken by the executor: the callback duration (dispatcher and
native call; `budget_callback`, manager.c) and the queue latency (post to
dispatch; `budget_latency`). Today the runtime keeps only their maxima and
five coarse duration classes (<1 ms, <10 ms, <80 ms, ≤100 ms, over), so a
distribution needs new instrumentation (below).

**Absolute requirements (unchanged, every run, both phases).** 0 callbacks
over `CONFIG_ROUNDIE_REP4_CALLBACK_BUDGET_US`, 0 dropped events, the runner's
`bench run` check (UNLOADED, no error, nothing left allocated or
outstanding); coalesced events reported. They are checked on the production
image's own counters as well as on the instrumented build. One violation
fails the gate.

**Limits derived from the runtime's requirements** (fact: source and Kconfig
defaults; the allocations marked *decision* are proposals for the user, not
fitted to any result):

| Metric (per boot) | Limit | Derivation |
| --- | --- | --- |
| Callback duration, P99.9 | 1000 µs | Batch budget `ROUNDIE_REP4_BATCH_US` 4000 µs must deliver one event of each of the `ROUNDIE_REP4_TIMER_QUOTA` 4 timers, which can fall due on the same tick, before it yields: 4000 / 4. |
| Queue latency, maximum | 14 ms | Executor contract (`ROUNDIE_REP4_BATCH_US` help): a busy executor delivers for at most one batch, then yields for at least one tick; batch 4 ms + tick 10 ms (`CONFIG_FREERTOS_HZ` 100). |
| Queue latency, P99.9 | 2000 µs | *Decision:* at most 10 % of the shortest event period, the motion stream's 20 ms (`period_min_us`), so delivery jitter stays within a tenth of a sample interval. |
| Callback duration, mean | 143 µs | *Decision:* dispatch overhead at most 2 % of the executor core (core 1) at the highest event rate one application can request: 4 timers × 20/s + motion 50/s + 10/s for the low-rate services (assumption) = 140/s; 20 ms/s ÷ 140. |

The measured order of magnitude today (bench maxima about 300 µs, 0.3.206)
is well inside these limits; the limits guard the requirements, the
tolerance below guards against drift.

**Regression tolerance (relative part).** δ = 10 % of the metric's limit,
not of the baseline: 100 µs for callback P99.9, 200 µs for latency P99.9,
14 µs for the mean callback duration (*decision*: one change may consume at
most a tenth of the requirement's allowance). The maximum latency is checked
only against its limit (a maximum has no usable sampling distribution).

**Instrumentation (to implement after acceptance).** A diagnostic-only
Kconfig option (default n) adds to the executor, per instance: histograms of
callback duration and queue latency with 8 µs linear bins up to 4088 µs and
an overflow bin with the exact maximum (percentile error ≤ 8 µs, below every
δ), plus count, sum, maximum and the first callback's duration after load.
2 × 512 × 4 B = 4 KiB, placed in PSRAM (updated only in executor task
context, never from an ISR or with the cache disabled), so the internal heap
(P1) is not touched. Read out through a new `RS1` diagnostic line. Baseline
and candidate are both built with the option; the overhead (a bin index and
two increments per event) is the same in both.

**Conditions.** As in 10.8: baseline rebuilt from the last accepted commit
with the candidate's toolchain, both images in the two OTA slots, boots
alternating B, C, B, C, ..., same board without a debugger, idle board, same
power source, battery level and USB state recorded per boot.

**Protocol (fixed before any candidate data).** 10 boots per image. After
each boot: registry `allowed` 1, 30 s idle, then 4 runs of 60 s.
- Cold start: run 1, plus the first callback after each load (reported
  separately; the limits apply unchanged, requirements do not relax at
  start).
- Steady state: runs 2–4, their histograms pooled into one per boot (about
  12 000 events, so P99.9 rests on about 12 tail events). Runs of one boot
  are treated as dependent: the boot is the unit, never the run.
- Per boot and phase: P50, P99, P99.9, mean, maximum of both quantities.

**Decision.**
1. Absolute requirements and limits: every boot of the candidate meets them
   (10 of 10), in both phases.
2. Relative, per metric with a δ and per phase: Hodges–Lehmann shift
   (candidate minus baseline) of the 10 per-boot values with its exact
   one-sided 95 % Mann–Whitney bound. PASS: upper bound ≤ δ. FAIL: lower
   bound > 0 and estimate > δ. Otherwise INCONCLUSIVE: one repeat of the
   whole protocol, after which the result stands.
3. The gate passes when 1 holds and every relative test passes. P50, P99,
   the per-run tables and the between-boot spread are reported, not gated.

**Cost.** About 6 minutes per boot, about 2 hours per A/B; no multi-day run.

**Accepted by the user (2026-12-28):** the three *decision* allocations
(10 % of the shortest period, 2 % CPU at 140 events/s, δ = 10 % of the
limit), the 140 events/s assumption, and adding the diagnostic histogram
option to the executor.

**Implementation (2026-12-28, before any gate data).**
`CONFIG_ROUNDIE_DISPATCH_HISTOGRAM` (manager.c, dispatch_hist.c); readout
`RE1 DISPATCH` (`tools/roundie_dispatch.py`), next to `RE1 BUDGET`: the
counters belong to the runtime diagnostics, so the "RS1 line" of the text
above is implemented on RE1. Runner `tools/hardware_validation/run_dispatch_v2.py`,
decision `tools/dispatch_gate.py`, host tests `tests/test_dispatch_gate.py`.
Fixed before data:
- Quantiles are the upper edge of the bin holding the ceil(q·N)-th value,
  capped by the exact maximum (overestimate at most 8 µs).
- The first callback after each load, a single value, is checked against
  the per-event duration limit (1000 µs, the callback P99.9 limit).
- The exact Mann–Whitney bound assumes no ties; per-boot P99.9 values are
  multiples of 8 µs and can tie, which makes the bound approximate.
- Baseline: d251cb2 (E5b.1, the baseline of the 2026-12-16 A/B) with the
  instrumentation applied unchanged (`0.3.215-e5b1base-disp`); candidate:
  `eabi` with the option (`0.3.214-disp`). Same rep4_bench ELF for both.

**Deviation (2026-12-28, before data).** d251cb2 rejects packages in the
EABI-F manifest format (`manifest-unsupported`, then `manifest-declaration`
in the host check). The baseline therefore gets rep4_bench built from its
own tree (same `bench.c`) and that tree's package tool
(`--baseline-elf-dir`, `--baseline-tools`, e209301); the ELF hash is
recorded per boot. Two aborted starts before any boot data, kept locally.

**Result (2026-12-28, 17:04–18:51 local, board 98:7C, runner at ce4d180;
evidence `trace-archive/e5b2/dispatch-v2/`, local, not in Git): PASS.**
- 10 boots per image, alternating; every run met the absolute
  requirements (0 over budget, 0 dropped, 0 allocations and outstanding,
  histogram instance matched). About 168,100 callbacks per image.
- Relative tests, cold and steady (HL estimate, 95 % bounds): callback
  P99.9 0 µs (0, 0); latency P99.9 −8 µs (−8, −8); callback mean
  +1.79 µs (1.73, 2.04) cold and +1.93 µs (1.80, 2.00) steady, against
  δ 14 µs. Every verdict PASS.
- Steady per-boot callback P99.9: 16 µs both images (one baseline boot
  24 µs); latency P99.9 120–128 µs baseline, 112–115 µs candidate.
- **Reported, not gated:** the candidate's single-callback maximum is
  1481–1651 µs in 6 of 10 boots (15 of 40 runs; corrected from "7" after
  a recount of `candidate.json`), the baseline's at most 405 µs. It is
  above the 1000 µs per-event value used for the first callback, and the
  mean callback is about 2 µs (25 %) longer.
- **Outlier analysis (2026-12-29).** From the histograms (verified): every
  run of both images has exactly one callback of 288–400 µs (the bench's
  `on_start`, whose motion subscription wakes the sampler); the candidate's
  1.5 ms callback is a second, separate one, at most one per run, and
  clusters by boot (boots 0 and 9: 4 of 4 runs; boots 1, 6, 7, 8: none).
  Source difference (verified, `git diff d251cb2 3c3f467`): EABI-F D1 added
  `motion4_stopped`, a stop hook that notifies the motion sampler at once;
  before, the sampler noticed the closed subscription at its next period.
  The sampler runs at priority 4 on the executor's core (executor 2), so
  its sensor stop preempts the executor's stop path.
  Device measurement (0.3.220-cbdiag, scratch build of 5296bed with a log
  line per lifecycle callback and around the stop hooks, not committed;
  2 boots, 22 start/stop cycles; `trace-archive/e5b2/cbdiag*`): the sensor
  stop, including its `QMI8658 run (stop)` log line, takes 1181–2368 µs.
  It ran either inside the stop hooks (`stop hooks` 1.2–2.4 ms, before
  `on_stop`; 13 cycles) or after `on_stop` (9 cycles); `on_stop` itself
  took 39–75 µs, `on_start` 295–336 µs. The case where it lands inside
  `on_stop` was not observed (0 of 22).
  **Hypothesis (not verified):** the A/B outlier is that third case, the
  sampler's stop work preempting the app's `on_stop`; its size matches.
  It is system work charged to an app callback, not a slower dispatch or
  application path. Not changed: moving the sensor stop or its log out of
  the executor core's priority-4 task is a design decision.
  Second device run (0.3.222-cbdiag2: the same plus a timer around the
  stop's log line and its I²C writes; 8 cycles;
  `trace-archive/e5b2/cbdiag-split/`): wall time of the log line
  2.2–7.8 ms, of the I²C writes 11–17 ms, yet the stop hooks it landed in
  (2 of 8) grew only to 1.26–1.31 ms. So the sampler mostly blocks (console
  output, I²C completion) and the executor runs meanwhile; the executor
  loses about 1.2–1.3 ms of CPU. The wall times are inflated by the
  diagnostic lines themselves; the split of the CPU share between the log
  line and the I²C driver was not measured.
- **Options (2026-12-29, none applied; the A/B share is the hypothesis
  above).**
  1. *Leave and document.* Cost none. The dispatch v2 gate passed; the
     outlier is unbudgeted system work of about 1.3 ms once per stop.
     Risk: the callback histogram stays polluted by it.
  2. *Stop the sensor after the instance is unloaded* (apply the demand
     change from the unload path instead of the stop hook). Cost: small
     (move where `motion4_stopped`'s demand change is applied, a host test
     for the ordering). The sensor runs a few milliseconds longer than with
     D1, still far less than the period D1 removed. Risk: low; it must keep
     the sampler from waking on its own period and stopping during the
     stop path. Removes the work from all app callbacks, not just
     `on_stop`.
  3. *Sampler on the other core.* Cost: one line plus a dispatch
     measurement. Risk: measured cost already known: an event posted from
     the other core reached the executor after 3.4 ms (mean) instead of
     0.15 ms (docs/device-services.md section 12.9), the reason it is on
     this core. Not recommended.
  4. *Sampler below the executor's priority.* Cost: one line. Risk:
     motion reads wait behind every callback (budget up to the TWDT), so
     the FIFO can overflow and samples are lost. Not recommended without
     FIFO-depth analysis.
  5. *Drop or demote the `QMI8658 run (stop)` log line.* Cost: small.
     Risk: it removes diagnostics kept for the QMI8658 stalled-start issue,
     and the gain is an unmeasured part of the 1.3 ms. Not recommended
     unless the same data stays readable through a command.
  Recommendation: 1 now; 2 if callback timing must exclude system work,
  checked by a host test and a short start/stop smoke.

## 11. E5b.2: audit of the event-driven architecture

Status: IN PROGRESS, gate NO-GO (docs/roadmap.md "E5b.2", docs/progress.md
"Stage E5b.2"). Sources are at 0.3.200-e5b2 unless stated.

### 11.1 Fixes and their tests (fact: source, host tests)

| Commit | Defect | Regression test |
|---|---|---|
| 1d5b914 | a failed stop, or a driver-side stop after the QMI8658 restart failed, left the motion sampler believing the sensor ran | `test_rep4_motion` sampler model (`READ_NOT_RUNNING`, failed stop) |
| be5394c | a lease granted to an application did not wake the GUI | runner `display` lease wake check (60fbaa7) |
| 5b50a58 | the launcher spinner was reached after `lv_obj_clean` freed it (11.3) | `launcher_tests spinner-clean` (aborts without the fix) |
| 8fbbbfa | label changes made after `lv_timer_handler()` waited for the next deadline | host GUI test of the deadline re-read |
| 2bc7b53 | 6DOF outputs before the gyroscope started gave `gyro-valid` failures | `test_rep4_motion` `qmi8658_hold_for_gyro`; motion100 201 PASS, 0 `gyro-valid` (0.3.200) |
| c01b8d0 | P0: stack-monitor livelock in the alloca exception | docs/elf-runtime-hardening-m9-1.md P0 section; 8 of 8 mutations killed |
| ca888b4 | no repeatable QMI8658 recovery test | `run_rep4_diag --only motion_recovery`; `test_run_rep4_diag` |

### 11.2 Event inventory and wake paths (from source; inferences labelled)

| Producer | Primitive | Consumer | Expected behaviour | Timeout / deadline |
|---|---|---|---|---|
| Touch IRQ (CST816S), BOOT GPIO ISR | `xSemaphoreGiveFromISR(gui_wake_semaphore)` | GUI loop | next pass reads input; a give before the take is kept (binary semaphore) | LVGL next-timer deadline; at most `GUI_WATCHDOG_WAIT_MS` (2 s) while subscribed to the TWDT |
| UI bridge, launcher, power policy, watch face, lease grant | `gui_wake()` → `xSemaphoreGive` | GUI loop | command drained in the next pass | as above |
| LVGL changes after `lv_timer_handler()` in the same pass | `lv_timer_get_time_until_next()` re-read | GUI loop | deadline 0, rendered in the next pass | — |
| LCD DMA done ISR | task notification | GUI flush wait | frame completes | 2 s → transfer error |
| UI transition request | `transition_semaphore` | requester (executor) | waits for the GUI to apply a screen change | bounded ticks |
| Motion demand | `xTaskNotifyGive(motion_task)` | motion sampler (core 1) | restart or stop with the new demand; a notification during handling is kept | sampling period (`xTaskDelayUntil`); backoff 100 ms → 1 s after a failure |
| Application events, executor requests | `requests` queue + binary `signal` | AppExecutor | event dispatched; a give before the take is kept | application deadline (one-shot `esp_timer`), else tick wait |
| IO requests (USB protocol) | `xQueueSend` + `xTaskNotifyGive` | io_worker | request handled | heartbeat 1 s with a pending deadline, 5 s idle |
| io_worker park and resume (Flash writes) | `resume_signal` | io_worker | resumes after the writer | 1 s per take, repeated |
| Power policy deadline | `roundie_elf_power4_next_poll` → GUI deadline | GUI loop | screen timeout and lease expiry evaluated at the deadline | none when idle without a lease |
| system_worker | `vTaskDelay` / heartbeat | system_worker | battery and storage housekeeping | 1 s until BootGuard STABLE, then 5 s |

- **Lost wakeups (inference from source).** Every consumer that sleeps on a
  binary semaphore or a task notification computes its deadline first and
  then takes; producers give unconditionally. A give between the deadline
  computation and the take ends the take at once; a give during handling is
  kept for the next take. Coalesced gives are harmless because consumers
  drain all queued work per pass (queues) or re-read state (GUI, motion).
- **Touch flag (fact: source, `roundie_board_touch_read`, both boards).** The
  GUI clears `touch_irq_pending` before it reads the controller, so an
  interrupt that arrives between the test and the read is not lost: the read
  that follows sees the newer state, and an interrupt after the clear sets
  the flag again for the next pass.
- **ISR context (fact: source).** The touch and BOOT callbacks only set a
  flag, stamp `esp_timer_get_time()` under a spinlock
  (`roundie_input_latency_isr`) and give the semaphore with
  `portYIELD_FROM_ISR`. The GPIO ISR service is installed without
  `ESP_INTR_FLAG_IRAM`, so these handlers run from Flash and are masked while
  the cache is off during Flash writes; an edge during a write is serviced
  afterwards (inference: the GPIO interrupt status stays latched; not
  measured).
- **Tick and time overflow (fact: source).** Deadlines are `int64_t`
  microseconds from `esp_timer_get_time()`; `xTaskDelayUntil` is
  wrap-safe. Simultaneous deadlines resolve in one pass.
- **Screen off and on.** Covered functionally by the runner's `display`
  suite (screen off/on must end the keep-on lease) and the soak's idle step;
  0.3.200: services 105 PASS, soak PENDING.

### 11.3 Spinner `LoadProhibited` (0.3.174, about 66 h)

- **Fact (E5b.1 record, 10.7):** after about 66 h on battery, SOC 0 %,
  2855 mV, a LoadProhibited in the `lv_spinner` animation →
  `lv_arc_set_start_angle` → `get_selector_style_prop`. Only the serial
  panic lines exist; core dump capture was not enabled.
- **Fact (source at cd50958^):** both spinners were created once and
  animated for ever, also behind the watch face and launcher. Every LVGL
  call comes from the GUI task; application callbacks reach LVGL only
  through the UI-command queue. LVGL 9.5 deletes an object's animations with
  the object, so an animation that outlives its spinner is ruled out.
- **Fact (E5b.2, 5b50a58):** E5b.1 added screen handlers that used the
  launcher's static spinner after the Safe Mode switch had cleaned the
  screen (use after free). Fixed and host-tested. This code did not exist
  on 0.3.174, so it does not explain that panic.
- **Hypotheses (unconfirmed):** H1 heap corruption elsewhere, surfacing in
  the object touched 30 times a second; H2 undervoltage (2855 mV) causing
  bad PSRAM or Flash reads; H3 GUI stack overflow (no canary report; GUI
  high-water mark ample in every HEALTH sample since).
- **Mitigation, not a cause:** since E5b.1 the spinners animate only while
  their screen is shown. The USB-powered 72 h soak with heap, largest-block
  and stack telemetry is PENDING. Enabling a core dump to Flash for the next
  occurrence is a separate decision (it writes the coredump partition on a
  panic).

### 11.4 Watchdog and heartbeat margins

- TWDT 10 s with panic (fact: sdkconfig). Feed periods (fact: source):
  GUI at most every 2 s while subscribed; io_worker and system_worker 1 s
  while a deadline is pending (system_worker until BootGuard STABLE), 5 s
  idle (E5b.1, `IO_IDLE_HEARTBEAT_MS`, `SYSTEM_IDLE_HEARTBEAT_MS`).
- Measured longest feed gaps (RS1 IOSTAT, 1.85B): 0.3.185 io_worker 1.95 s,
  system 2.08 s, GUI 0.06 s; 0.3.200 after the REP4 runner io_worker 4.41 s,
  system 5.01 s, GUI 0.99 s. The 0.3.200 values match the 5 s idle heartbeat
  plus one 10 ms tick (inference from source; the earlier 0.3.185 window
  was short and busy). Minimum measured margin to the TWDT: about 5 s.
- The soak fails on a gap above 6 s (5585fb8: the TWDT minus a 4 s margin).
  72 h maxima: PENDING (soak).

### 11.5 Touch and BOOT latency

- Instrumentation (c2e820c, `RS1 INLAT`): interrupt to GUI pass, to the
  LVGL read and to the flush, with count, mean, P50, P95, P99 and maximum.
- 0.3.185 and 0.3.200: 0 interrupts, 0 samples, because nobody touched the
  board. PENDING: a session with physical touches and BOOT presses
  (needs a person; not blocking unattended work).

### 11.6 Remaining CPU activity

- E5b.1 accounted the idle wakes with a trace build (10.2). The E5b.2 changes
  add no periodic wake in the idle state (fact: source of 11.1; the lease
  wake and the sampler restart are event-driven).
- PENDING experiment: a SystemView capture of the idle face and of the
  screen-off state on a trace build of the current tree, compared with
  10.2 (wakes per second per source); acceptance: every periodic wake is
  attributed to a named source. Runs after the soak; the board is in use.

### 11.7 QMI8658 recovery model

- Driver (fact: source, `qmi8658_read`): two reads in a row with the same
  sample stamp mean the outputs stopped; the driver stops and starts the
  sensor and counts it in `recoveries`. A failed internal restart returns
  `NOT_RUNNING` to the sampler, which starts the sensor again with the
  backoff (1d5b914).
- Sampler (fact: host test): failed starts and stops are retried with a
  100 ms → 1 s backoff; a failed start is never recorded as served.
- Device test (ca888b4): `run_rep4_diag --only motion_recovery --cycles 3
  --nack-ms 30000`: a 30 s address NACK during a motion cycle (checks INFO,
  reclaim must pass), then a clean cycle must pass, and no reset. PENDING:
  queued after the soak. The soak itself injects a 2 s NACK every fourth
  round.
- Not covered on the device: the frozen-stamp restart (no injection hook);
  a bus held busy (SDA low), see 10.4.
