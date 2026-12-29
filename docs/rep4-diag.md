# ABI 4 diagnostic application (EXPERIMENTAL)

ABI 4 is not frozen. This application and this procedure check the ABI 4
foundation (docs/device-services.md, F4–F6) on the desktop and on both boards.
The limits it reads (`core.limits`) are the current Kconfig defaults of the
menu "ABI 4 runtime limits". They are temporary and are not platform limits.

## Sources and build

- `examples/rep4_diag_elf/diag.c` is built only from the public SDK: the
  headers `include/rep/rep4.h` and `include/rep/rep4_storage.h`, and
  `sdk/cmake/Rep4App.cmake`. It uses no IDF, FreeRTOS, LVGL or board symbol, so
  one ELF serves both boards.
- `REP4_DIAG_FAULT=1..6` gives the fault-injection builds (table below).
  `REP4_DIAG_FLOOD_PERCENT` (default 25) is the share of the callback budget
  each flood callback spends busy.

```sh
. "$IDF_PATH/export.sh"            # IDF v6.1, GCC 15.2.0 (checked by the module)
cmake -S examples/rep4_diag_elf -B build/rep4-diag
cmake --build build/rep4-diag      # rep4_diag.app.elf, rep4_fault1..6.app.elf
python3 tools/roundie_elf.py inspect build/rep4-diag/rep4_diag.app.elf   # abi 4, 0 imports
python3 tools/roundie_package.py build build/rep4-diag/rep4_diag.app.elf \
    --output build/rep4-diag/rep4_diag.rpk --id org.roundie.rep4diag \
    --name "ABI4 Diagnostics" --version 1.0.0          # RPK2, target esp32s3.rep1
```

The desktop builds the same source for x86-64 with
`tools/roundie_native_app.py diag.c --entry rep_app_entry_v4` and target
`linux-x64.rep1`.

## Output

Every result is one `core->log` line, which appears as `rep_app` in the device
log:

```text
DIAG <check> PASS|FAIL [values]   a documented behaviour, checked
DIAG <topic> <values>              a measurement
DIAG summary pass=N fail=M         after the last automatic phase
DIAG ready: ...                    reclaim phase armed; the host drives the rest
```

The phases run in this order: start (discovery, limits, allocations, heap
quota), timing, oneshot, quota, storage, flood, then reclaim. The storage phase
first removes the files an earlier run may have left (application files
persist; a run stopped midway leaves them) and reports their number as
`leftovers`. In the reclaim
phase the application deliberately leaves allocations, timers and a storage
write open. Its `stop` callback leaves them open as well.

## Verified on the desktop (host, 2026-12-09)

These results come from the test
`test_desktop.DesktopRunTests.test_rep4_diagnostics_pass_and_reclaim`, run
under ASan/UBSan with real time:

- 33 PASS, 0 FAIL;
- after 5 SUSPEND/RESUME cycles, STOP and UNLOAD:
  - `alloc=0`;
  - `acquired = released + reclaimed`, with reclaimed > 0;
  - `resources` is identical before START and after UNLOAD.

Measurements from one run on an otherwise idle desktop (not a reference):

| Measurement | Value |
|---|---|
| Timing intervals | 49.8–50.2 ms at the 50 ms minimum period |
| Delivery latency when idle | ≤ 2 µs |
| Storage round trip | 5–10 ms |
| Flood (3 timers at 50 ms, 25 ms busy callbacks) | 79 events carried 118 expirations of about 120 periods; 39 updates coalesced, 0 dropped |

Flood checks (since 2026-12-09):

- `flood-every-period-counted`: for each flood timer, the expirations
  delivered equal the periods that ended by the post time of its last
  delivery, within the uncertainty of its start (the two clock readings
  around `timer_start`). Periods still pending when the flood ends are neither
  delivered nor expected. The previous check allowed two periods per timer at
  the end; on the 1.85B a timer waits longer than that under the flood (see
  below), so it failed without any period being lost.
- `flood-no-starvation`: every flood timer has a delivery in the second half
  of the flood. Section 9.3 bounds how long a state record waits; it does not
  promise an equal share, and on the desktop one of three timers receives 8 of
  78 deliveries (`least_deliveries` in `DIAG flood`).

Before commit `9af66f3` the flood starved the third timer. With that commit's
aging disabled (mutation of `rep4_events.c`), `flood-delivered` and
`flood-no-starvation` fail on the desktop.

## Serial port: log and tools together

The tools open the board's USB port exclusively, and the board writes its log
(with the `rep_app` lines) and the protocol replies to the same port.
`tools/roundie_serial_hub.py` owns the port, logs every line with host time
stamps and offers the port to the tools through a pseudo-terminal:

```sh
python3 tools/roundie_serial_hub.py --port /dev/serial/by-id/usb-Espressif_..._<MAC>-if00 \
    --link /tmp/roundie.tty --log device.log &
python3 tools/roundie_elf.py --port /tmp/roundie.tty status
```

It opens the port without resetting the board, reopens it after a restart
or panic and keeps the panic output in the log. One tool at a time uses the
link. Verified on the 1.85B on 2026-12-09: OTA uploads, package installs and
every step below ran through it with the log captured.

### Board ownership

Several agents (Claude Code, Codex) and projects share this host and its
boards. The tty lock (pyserial and esptool flock the port) lasts only for one
open, and OpenOCD does not open the tty at all. `tools/hw_lock.py` adds one
lock per physical board, keyed by its `/dev/serial/by-id` name (USB serial
number, i.e. the MAC), not by the ttyACM number:

- `roundie_time.open_serial`, the serial hub, `flash_rep.py` and
  `flash_bringup.py` take it themselves and hold it until they exit. The hub
  therefore owns the board for its whole life, including the gap while the
  board re-enumerates after a reset. Tools on the hub's pty need no lock.
- Anything else that reaches the board (OpenOCD, `idf.py flash`, `esptool`,
  a monitor) runs under it:
  `python3 tools/hw_lock.py run --port <by-id path> --owner <session> -- <command>`.
- `python3 tools/hw_lock.py status` lists each board, the lock owner (pid,
  owner label, command, cwd, since) and every process with the tty open.
  Check it before hardware work and again after a resumed or interrupted task;
  `hw_lock.py check --port <by-id path>` exits 0 only when the calling
  process tree holds the lock.
- The kernel drops the lock when its holder exits or is killed, so no stale
  lock remains. A busy board is refused at once (exit 75) with the owner's
  details; never stop another owner's process to take a board.
- The lock is advisory. A program that neither uses this tool nor flocks
  `/tmp/hw-locks/<by-id name>.lock` (other projects use
  `flock -n /tmp/hw-locks/<by-id name>.lock <command>`) is not stopped.
  A hub or tool started before this lock existed holds only the tty lock;
  `status` shows it as an open tty with the board lock free.

Parallel work: give each independent stream its own Git worktree with its own
build directory, `sdkconfig` and `managed_components`; do not share
`managed_components` through writable symlinks. Only read-only caches (the
ESP-IDF tools and the component download cache) are shared.

## Unattended runner

`tools/hardware_validation/run_rep4_diag.py` runs steps 2–7 through the hub
and writes a JSON report:

```sh
python3 tools/hardware_validation/run_rep4_diag.py --port /tmp/roundie.tty --log device.log \
    --elf-dir build/rep4-diag --report rep4.json            # diag, early, ack, fault
```

- `diag`: steps 2–6, `--cycles` times.
- `early`: STOP and UNLOAD at a random time within `--early-window` seconds
  of the launch, so that timers, storage operations or the flood are in
  flight.
- `ack`: T_ack (§8.4 step 6). `RE1 HOLD <instance> <ms>`, a command of
  development images only, takes a system hold that a timer releases after
  `<ms>`; no service takes holds yet. A hold shorter than the remaining
  T_ack makes the unload wait, a longer one ends in UNLOAD_BLOCKED until the
  late release. The status reply carries `"ack": [holds, unload_blocked,
  ack_wait_us, ack_wait_max_us]`.
- `fault`: step 7.
- `power`: the power service application `rep4_power`
  (`examples/rep4_diag_elf/power.c`, docs/device-services.md §12.10), run
  `--cycles` times. It checks discovery, the reading and its events for 12 s
  and writes `power.txt` (key=value lines) to its private storage. The runner
  reads that file with `RE1 APPDATA <package-id> <name>` (development images
  only; at most 640 bytes, returned as hex; names `[A-Za-z0-9._-]`, no
  leading dot, so no path leaves the package's directory), checks `pass`,
  `fail` and `done=1` for the current instance, and compares the reading with
  `roundie_gauge.py battery` (voltage ±60 mV, percent ±2, charging and
  presence equal). The result never depends on a log line.
- `display`: the display service and power leases (docs/device-services.md
  §11.3 and §12.3), application `rep4_display`
  (`examples/rep4_diag_elf/display.c`), run `--cycles` times on a lit screen.
  It checks the geometry and the state, takes a brightness and a keep-on
  lease, follows their effect in the state events, releases the brightness
  lease and waits. The runner then turns the screen off and on as the user
  would (`roundie_power.py screen-off`/`screen-on`), which must end the
  keep-on lease with `USER`, report OFF without `KEPT_ON` and refuse a new
  keep-on (`DENIED`). The application writes `display.txt`; the runner reads
  it with `RE1 APPDATA` and compares the recorded user level with
  `roundie_power.py status` before and after. The log line "ready for
  screen-off" only times the runner's action; no result depends on it.
- `motion`: the motion service (docs/device-services.md §12.9), application
  `rep4_motion` (`examples/rep4_diag_elf/motion.c`), run `--cycles` times
  with the board at rest. It checks describe and the arguments, samples the
  accelerometer at the minimum period (gravity, no full-scale reading, z
  spread, sequence, intervals, latency), closes the subscription and expects
  no event, then samples both sensors at 100 ms and, with a gyroscope, the
  gyroscope alone (no acceleration flag, at rest below 10 dps). After the
  log line "ready for suspend" (timing only) the runner suspends the
  application for 1 s and resumes it; the application checks `F_GAP`, a
  fresh sample and no event while suspended. It then holds no subscription
  for 12 s ("ready for idle load") and takes 1000 samples of both sensors at
  the minimum period ("ready for load"); in each the runner measures RTC
  reads (another I²C client) and GUI frames on the same screen. The
  application records subscribe-to-first-sample times and the loaded
  latency and intervals, and writes `motion.txt` and `motion2.txt` (one file
  exceeds the 640-byte `RE1 APPDATA` reply). The runner reads them only after
  the log line "report written" of this instance (instance numbers restart
  after a reboot, so a file from an earlier boot can carry the same one;
  display and audio_out wait the same way), then does the reclaim checks
  after STOP + UNLOAD. The numbers form the performance baseline of
  device-services.md §12.9.
- `rep4_input` (`examples/rep4_diag_elf/input.c`, docs/device-services.md
  §12.4): not yet a runner mode. It checks describe, the arguments, one
  subscription and a second `BUSY`, `latest()` before a gesture, then every
  pointer event (gesture ids, previous gesture's end, start kept, `latest()`),
  logs "DIAG input gesture <id> end=UP|CANCEL recognized=<n> x= y=" per
  gesture and writes `input.txt` 20 s after the start. Touch the screen
  during those 20 s to exercise gestures.
- `rep4_draw` (`examples/rep4_diag_elf/draw.c`, docs/device-services.md
  §12.5): not yet a runner mode. It checks describe, the attach and submit
  arguments, one canvas and a second `BUSY`, two frames and a third `BUSY`,
  then animates a translucent sprite over a gradient (crossing the edges),
  double buffered and paced by `FRAME_DONE`, and writes `draw.txt` 12 s after
  the start (frames, fps, application draw time, submit-to-present and copy
  times).
- `rep4_sprite` (`examples/rep4_diag_elf/sprite.c`, docs/device-services.md
  §12.5): not yet a runner mode. Its package needs resources
  (`tools/hardware_validation/rep4_sprite_resources.py` `images()`, with
  resource 2 corrupted after packing by `corrupt()`; the host tool refuses to
  upload that file, so the smoke uploads it with `roundie_package.upload()`
  directly). It loads four resources and a missing index, checks the
  refusals (`REP_ERR_IO`, `REP_ERR_INVALID`, `REP_ERR_STALE`), draws a scene
  only with `resource_draw`, and writes `sprite.txt` 12 s after the start.
- `rep4_ui` (`examples/rep4_diag_elf/ui.c`, docs/device-services.md §12.2):
  not yet a runner mode. It opens a view, creates seven widgets, checks the
  refusals (a second view, a `draw` canvas while the view is open, the widget
  limit, malformed specs and properties, closed handles, a second `CANVAS`),
  attaches a `draw` canvas to its `CANVAS` widget (and checks the refusals
  for a button and an unknown id) and draws frames paced by FRAME_DONE until
  the report (`canvas_frames`, `canvas_busy`), then logs
  `DIAG ui ready gen=G button=B list=L slider=S edge=E`. The smoke injects
  `UI PRESS` and `UI VALUE` for those ids (`tools/roundie_ui.py`, one
  injection at a time; not touch) and reads `ui.txt` 10 s after the start.
- `rep4_random` (`examples/rep4_diag_elf/random.c`): not a runner mode. The
  refusals of the random service, `fill` and 6000 dice throws; report
  `random.txt`. Its `start` callback takes about 166 ms on the 1.85B, over the
  100 ms budget (all the throws run in it).
- `rep4_deadline` (`examples/rep4_diag_elf/deadline.c`): not a runner mode.
  The refusals, limits and states of the deadline service and `time.now`;
  report `deadline.txt`, including `arm_at` (refusals, arm, cancel). It leaves
  a 20 s deadline armed; the device log
  shows `deadline: fired: …` after the application has ended.
- `rep4_allsvc` (`examples/rep4_diag_elf/allsvc.c`): not a runner mode. Every
  ABI 4 service at once for 30 s: a `ui` view with a `CANVAS` widget drawn
  with a package resource, `audio_out` and `audio_in` at 16 kHz, motion,
  input, display, power with a keep-screen-on lease, and a storage
  write/read/remove about once a second; report `allsvc.txt`. Measured
  (1.85B, 0.3.236-seq, 2026-12-29, `trace-archive/e6/allsvc/`): 124 checks
  pass, 0 fail; 1816 frames; audio 975 KB out and 948 KB in, no underrun or
  overrun; 1489 motion samples; 30 storage cycles; callback maximum 16.3 ms,
  latency maximum 28.4 ms; nothing dropped; free memory back after unload. No
  input events (nobody touched the screen). Limits met on the way: the
  smallest timer period is 50 ms, the application heap quota is 4 KiB, `draw`
  cannot take the whole view while a `ui` view is open (use a `CANVAS`
  widget), and `audio_in` with `audio_out` needs one sample rate. `time`,
  `deadline`, `settings`, `random`, `network`, `http` and `media` are absent
  (`service_info` state 0).
- `audio_out`: the audio output service (docs/device-services.md §12.6),
  application `rep4_audio_out` (`examples/rep4_diag_elf/audio_out.c`), run
  `--cycles` times; it plays quiet tones on the speaker. It checks describe
  and the arguments, plays and drains a tone, starves the ring into
  `UNDERRUN` and `PAUSED`, then feeds it again. After the log line "ready
  for tone" the runner plays an RA1 tone (`roundie_audio.py tone`), which
  must end the session `PREEMPTED` and keep `open` `BUSY` while it plays;
  after "ready for suspend" the runner suspends and resumes the application,
  which must end the next session `SUSPENDED`. The log lines only time the
  runner's actions. The application writes `audio_out.txt`, read with
  `RE1 APPDATA`; the reclaim checks after STOP + UNLOAD include RA1
  `status` reporting no system stream.
- `audio_in`: the microphone service (docs/device-services.md §12.8),
  application `rep4_audio_in` (`examples/rep4_diag_elf/audio_in.c`, manifest
  permission `MIC`), run `--cycles` times; it plays a 1 kHz tone, so the
  room should be quiet. It checks discovery, the permission, describe and
  the arguments; records 1 s at 16 kHz and checks that read plus buffered
  bytes equal the recorded frames with no overrun; checks that `audio_out`
  at another rate is `BUSY`; plays a 1 kHz sine through `audio_out` at the
  same rate and requires its 1 kHz level in the recording to be 8 times the
  quiet level. After "ready for suspend" the runner suspends and resumes
  it, which must end the session `SUSPENDED`; a session closed by handle
  must free the microphones within 500 ms. It also times its own slowest
  callback and `on_start`. The application writes `audio_in.txt`, read with
  `RE1 APPDATA`; the reclaim checks include RA1 `status` reporting no
  capture (`capture` 0).

## Results on the Waveshare ESP32-S3-Touch-LCD-1.85B (2026-12-09)

Board: USB serial `28:84:85:87:98:7C`, RTC present (1.85B). Firmware: `rep`
variant, built from `eabi` with the changes of the same day (0.3.101-eabi to
0.3.104-eabi, installed by OTA; no erase, the 7 installed packages and the
settings kept). The final run used 0.3.104-eabi and the 33-check
application: 8 STOPs at 7–11 s to leave files behind, then 10 diagnostic
cycles, 10 early STOPs, 6 T_ack holds and the 6 fault builds (51 PASS; the 3
failures are the Safe Mode question below). Earlier runs on 0.3.102 and
0.3.103 gave the same measurements. Raw logs and JSON reports were kept outside the repository.

| Step | Result |
|---|---|
| 1 Baseline | PASS; log captured through the serial hub |
| 2 Install, launch | PASS; RPK2 install 3.6–4.0 s |
| 3 Summary | PASS: `pass=33 fail=0` on 10 of 10 launches (after the fixes below); the first launch removed 8 files left by stopped runs |
| 4 SUSPEND/RESUME ×5 | PASS on 10 of 10; ticks rise across the cycles |
| 5 Stop, unload | PASS on 10 of 10: UNLOADED, acquired 73 = released 64 + reclaimed 9, `alloc=0` |
| 6 Repeat ×10 | PASS: the memory snapshots after each unload are identical to the byte |
| Early STOP/UNLOAD | PASS on 51 of 51 (0.3–12 s, 5.5–11 s, 7–8 s and 7–11 s windows; storage operations open in the storage phase, the flood running); everything reclaimed, `alloc=0`, STOP + UNLOAD ≤ 0.21 s |
| T_ack | PASS on 6 of 6 (holds of 20 ms to 3 s), below |
| 7 Faults | 1, 5, 6 PASS; 2, 3, 4 restart and name the application, but the board then starts in Safe Mode (below) |

Measurements (10 launches unless stated; minimum / median / maximum):

| Measurement | Value |
|---|---|
| Timer intervals at the 50 ms minimum period | 49.976–49.990 ms minimum, 50.001–50.008 ms maximum |
| Timer delivery latency when idle | 71–73 µs |
| Storage operation round trip (LittleFS, `io_worker`) | 0.43–9.95 ms minimum, 331–410 ms maximum per launch |
| Flood (3 timers at 50 ms, 25 ms busy callbacks) | 49 events, 109 expirations, 13 coalesced, 0 dropped, 24 events/s, latency ≤ 40.07 ms, least-served timer 5 deliveries |
| Callback maximum (flood) | 25.05 ms; `over_budget` 0 |
| ELF load (relocation) | 9.4–9.8 ms; unload 0.52 ms |
| `init` / `suspend` / `resume` / `stop` | 48–54 µs / 75–77 µs / 89–90 µs / 145–200 µs |
| STOP + UNLOAD seen from the host | 0.04 s; up to 0.21 s with storage operations open |
| T_ack wait (hold released after the unload began) | 70.0, 150.0 ms (plain unload); 220.0, 970.0, 2970.0 ms (UNLOAD_BLOCKED, then completed) |
| Internal RAM free / largest block, loaded and after unload | 116387 / 43008 B (0.3.102), 111547 / 38912 B (0.3.103), 111675 / 38912 B (0.3.104), unchanged through every cycle |
| PSRAM free | 7038308 B before load, 7028060 B loaded (10 KiB image), restored after unload |
| OTA image upload | 1.23 MB through the hub |

Executor throughput under the flood is 24 deliveries/s on the board against 39
on the desktop: each delivery takes about 41 ms for a 25 ms callback.

**Measured cause (0.3.106–0.3.108, 2026-12-09, 8 diagnostic sessions).** The
executor logs its loop timing when an image is released (`Executor session`,
`executor.c`, measurement only). Every flood session gave the same numbers
within 0.1 %: 49 steps that used the batch budget, 25.12 ms each (the
callback), each followed by a yield (`vTaskDelay(1)`) of 14.81 ms on average
and at most 14.83 ms, all 49 longer than a tick plus 1 ms, and the tick
count advanced by exactly 1 across each yield (`yield_ticks=49`). So each
delivery is 25.1 ms of callback plus 14.8 ms of yield, about 40 ms, which is
the 24/s; the yield takes 37 % of the flood. Verified: the throughput limit
is the yield after a budget-exhausting batch, not the callback or the event
queue. Not explained: why a one-tick delay lasts 14.8 ms when the tick is
10 ms. A consistent reading (hypothesis) is that the executor (priority 2,
core 1) resumes about 4.9 ms after the tick that wakes it, so the yield
starts just after the next tick boundary and waits a whole tick plus that
delay. Pending experiment: timestamp the tick interrupt and the executor's
resume on core 1 (or enable FreeRTOS run-time statistics in a development
image) and find what runs on core 1 in those 4.9 ms; acceptance: the
4.9 ms is attributed to a task or interrupt. The batch budget and the yield
mechanism stay unchanged until that is known (no optimization without a
cause).

**Storage maximum latency (0.3.107–0.3.108).** The diagnostic application
now reports the step and index of its slowest operation, and the runtime
logs the slowest storage job of the session with its parts (`Slowest
storage job`, `storage4.c`, measurement only). In all 18 sessions the
maximum (330–420 ms) is a write in the quota step, at the same position
(completion 56 or 59 of 78), with 11 or 14 files in the application's
directory. Of 330.6–388.0 ms: 5.7–6.1 ms waiting for `io_worker`, ≤ 2 ms
delivering the completion, and 325–382 ms in the worker's run. The run's
usage scan (`opendir` and `stat` of every file, for the quota check) took
101–102 ms with 11 files and 133–135 ms with 14, about 9.3 ms per file; the
rest of the write (open, write, fsync, close, rename) 224–249 ms. For
comparison, `FSBENCH SMALL 300` (the same write sequence in an empty
directory, system worker, twice) had rounds of at most 107 ms: open with
`O_CREAT|O_TRUNC` up to 60 ms, rename 37 ms, fsync 29 ms, unlink 25 ms,
the slow rounds recurring every 5 rounds. Verified: the maximum is not
queueing or starvation of the priority-1 `io_worker`, and it grows with the
number of files in the directory. Hypothesis: LittleFS directory operations
are linear in the directory's entries (each `stat` searches the directory,
so the scan is quadratic) and the 5-round period is metadata compaction.
Options (not chosen; a decision): keep the usage per application instead of
scanning on each write, or bound the files per directory lower.

**Internal RAM (0.3.102 → 0.3.103, -4840 B).** The build logs show that
0.3.103 recompiled only `main/elf_diagnostics.c` (RE1 HOLD, `02a29d1`)
against 0.3.102; the log ring (`6f4e00f`) was already in 0.3.102. Building
the two source states again (`867d734` and `02a29d1`, same sdkconfig) gives
244714 and 245382 B of static DIRAM (`idf.py size`): 668 B. The remaining
≈ 4.2 KB is heap in use at the time of the reading, not image size; the
measurement point (after whatever the runner had done since boot) was not
fixed. The original images were not kept, so this cannot be checked
further. Within one image the reading moved by up to 200 B between boots;
0.3.106 read 808 B less than 0.3.105, matching its new static buffers
(FSBENCH SMALL). Since then every installed build is archived with its map
(below), and static use can be compared exactly.

**Build identification.** The crash record (RTC, version 4) now stores the
first 8 bytes of the panicking firmware's ELF SHA-256 (`firmware`); RS1
STATUS `elf` and the NVS copy's `image` name the image of the boot that read
the record, which after a rollback or an OTA is another one.
`tools/roundie_ota.py upload` archives the image's build directory (ELF,
map, image, sdkconfig, project description, git commit and dirty flag)
under `~/.local/share/roundie/builds/<ELF SHA-256>/` and refuses an image
not linked from that ELF; `tools/roundie_crash.py` finds the firmware ELF
there by the record's hash. Verified on the 1.85B (0.3.108): after fault 4
the record named `firmware d09b4bb53234d45d`, and the tool named the
firmware frames (`panic_abort`, `esp_system_abort`, `monitor_isr`) from the
archived ELF and the application frames (`recurse`) from
`rep4_fault4.app.debug.elf`. Builds are not reproducible
(`CONFIG_APP_REPRODUCIBLE_BUILD` is off), so a build not archived cannot be
recovered by rebuilding the same commit.

### Defects found on the board and fixed

1. **`log` waited for the UART** (section 11 "Blocking" of
   docs/device-services.md). The first launch measured a 240 ms `start`
   callback: each `rep_app` line took about 10 ms on UART0 at 115200 baud, the
   primary console. `roundie_elf.py` then refused every SUSPEND as an
   over-budget application. The log functions now queue the line
   (`log_ring.c`, 32 lines) and `io_worker` writes it. Afterwards the longest
   callback is the flood's 25 ms and `over_budget` stays 0. Host tests:
   `test_rep4_units.test_log_ring`, and `test_elf` checks that no line is
   written during the callback (fails on the old code).
2. **`flood-every-period-counted` failed** with 109 of about 120 periods.
   No period was lost: the check assumed at most two periods pending per timer
   at the end. Replaced by the exact per-timer count above.
3. **`roundie_elf.py` refused the UNLOAD_BLOCKED state** (12) as a malformed
   reply, so the quarantine could not be observed. Fixed, with a
   `test_roundie_elf` case that fails on the old code.
4. **The diagnostic application assumed empty storage.** The first launch on
   0.3.104 failed `storage-write` with `REP_ERR_LIMIT` (and the read and
   remove after it): an earlier run stopped in the quota step had left its 16
   quota files, which fill the 16-file quota. The runtime was right; the
   application now removes leftovers first (`storage-prepare`). The desktop
   test `test_rep4_diagnostics_clear_files_left_by_a_stopped_run` starts with
   16 such files and fails on the old application.

### Faults (step 7)

| Build | Observed |
|---|---|
| 1 | PASS: `Callback exceeded` 300 ms, `over_budget=1`, RUNNING, then a clean unload |
| 2 | Task watchdog after 10 s; crash record `origin app_code`, PC in `on_event`, ELF digest of `rep4_fault2.app.elf` |
| 3 | `StoreProhibited` at address 0; `origin app_code`, PC in `on_event`, digest matches |
| 4 | Executor stack monitor; `origin app_stack_overflow`, `recurse` on the stack, digest matches |
| 5 | PASS: `callback-start-or-policy`, UNLOADED, 3 acquired = 3 released, no restart |
| 6 | PASS: every misuse refused, no restart |

Rows 2–4 are from 0.3.104, where each was followed by Safe Mode `core`. On
0.3.105-eabi (2026-12-09, after the decision "Decided: an application fault
blocks the application" below) faults 1–6 all passed (6 PASS, 0 FAIL).
Faults 2 (raw reset 6, task watchdog), 3 and 4 (raw reset 4, panic) gave
crash origins `app_code`, `app_code` and `app_stack_overflow`; each time
the board started normally (safe 0, latch 0), logged `Package
org.roundie.rep4fault faulted and is blocked until it is updated or
removed`, and refused the next launch with `launch-blocked-package` once
packages were admitted (10 s stability). Faults 5 and 6 launched the same id
after its removal, so removal unblocked it. The stored diagnostic cause still
shows latch 5: it is the record of the 0.3.104 run, kept until the next
Safe Mode entry, and decides nothing. The first 0.3.105 attempt failed
fault 2 only because the runner launched before admission
(`registry-admission`); the runner now waits for it.

On 0.3.106-eabi (2026-12-09, after the BootGuard review: the block names
the package id and ELF digest, a crash record is used for one reset only,
RP1 `UNBLOCK`, RS1 CAUSE `active`) faults 1–6 all passed again (6 PASS,
0 FAIL). For faults 2–4 the runner checked the RP1 LIST `blocked` bit, sent
`UNBLOCK`, and saw the bit cleared. Faults 2 and 3 started normally with
`app_faults` 1 and 2 and CAUSE `active` 0 (the latch-5 cause left by
0.3.104 is reported as history). Fault 4 was the third application fault in
a row with no application session ending without a reset in between: `app_faults` 3
reached `ROUNDIE_BOOT_APP_FAULT_LIMIT`, BootGuard entered Safe Mode `core`
(latch 5, CAUSE `active` 1), the runner cleared it and rebooted, and faults
5 and 6 then passed in normal mode. So repeated application faults do not
bypass the boot-loop protection, even when each one is attributed and
blocked.

`tools/roundie_crash.py` symbolized all three records from the
`*.app.debug.elf` files. `roundie_safe.py cause` names
`fault_app org.roundie.rep4fault`.

**Decided: an application fault blocks the application.** On 0.3.104, after
faults 2, 3 and 4 the board started in Safe Mode with reason `core`, latch 5,
once per fault, not in a loop: BootGuard then entered Safe Mode after any
abnormal reset after the stable stage. On 2026-12-09 the project owner
decided that a crash attributed to the application blocks that application
instead ([safe-mode.md](safe-mode.md), "Application faults"; device-services
§8.5). From 0.3.105 the runner expects for faults 2–4: a normal start
(safe 0), crash origin `app_*`, and a refused launch
(`launch-blocked-package`); faults 5 and 6 launch the same id after its
removal, which checks the unblock.

**Open: core panic on 0.3.99.** On arrival (before this run) the board was in
Safe Mode after a `LoadProhibited` at address 0x1C (NULL + 28), PC
0x42049F0B, after about 5.45 days of uptime (Safe Mode reason `core`). The ELF of that image no longer exists, so the PC could not be
symbolized and the cause is unknown. The panic did not recur during this run.
Keep the `build-*` ELF of every image installed on a board for long runs.

### Detached save at stop (0.3.109–0.3.110, 2026-12-09)

The diagnostic application writes a counter to `saved.bin` in `on_stop` and
reads it back at the next start (docs/device-services.md §8.3). Runner
`--only diag --cycles 3` and `--only fault --faults 5`, 1.85B:

- every `on_stop` write returned `REP_OK` with handle 0, and
  `storage4: Detached write /storage/app-data/org.roundie.rep4diag/saved.bin: 0`
  followed the unload; STATUS `detached` was `[1, 0]` (one submitted, none
  pending) afterwards;
- the next launch read the previous value: 3→4→5→6 and 6→7→8→9 across two
  runs, also across the 0.3.109 → 0.3.110 OTA (the file stays in app-data);
- faults 2–4 (0.3.109) restarted with no `DIAG stop` line; fault 5 (failed
  start, 0.3.110) ran `on_stop` (`DIAG stop`) and unloaded with nothing left;
- 34 checks passed in every cycle; reclaim and memory snapshots as before.

Found on the way: the start burst overflows the application log ring
(`rep_app: N log lines dropped`), so the `saved-previous` line was missing in
some cycles; the runner then takes the saved value (previous + 1, set only
after a successful read) as the evidence. The 0.3.109 runner also expected
the reclaim write to be detached; it completes long before STOP, so only
`saved.bin` is checked. 0.3.110 additionally logs a write that was detached
while it ran (found by the review, not seen on the board).

## Results on the Waveshare ESP32-S3-Touch-AMOLED-1.75C

BLOCKED: no 1.75C board is available. Nothing was run and nothing is
inferred from the 1.85B.

## Device procedure

Run the procedure on each board: Waveshare ESP32-S3-Touch-LCD-1.85B and
ESP32-S3-Touch-AMOLED-1.75C.

The firmware is the `rep` variant of the commit under test. Flashing needs
the user's authorization. Install with the RPK2 package; no destructive Flash
operation is involved.

1. **Baseline.** Record the following, all as the baseline:

   ```sh
   python3 tools/roundie_elf.py --port "$PORT" status
   python3 tools/roundie_elf.py --port "$PORT" resources
   ```

   Also capture the device log, which carries the `rep_app` lines, through the
   console of the same USB port.

   Capture it with `tools/roundie_serial_hub.py` (above).
2. **Install and launch.**

   ```sh
   python3 tools/roundie_package.py --port "$PORT" upload build/rep4-diag/rep4_diag.rpk --install
   python3 tools/roundie_package.py --port "$PORT" launch org.roundie.rep4diag
   ```

   **Accept** when `install` and `launch` both succeed.
3. **Wait for the summary.** Wait until `DIAG ready` appears (about 10 s on
   the desktop).

   **Accept:**
   - `DIAG summary pass=N fail=0`;
   - `flood-every-period-counted PASS` and `flood-no-starvation PASS`.

   **Record:**
   - the `DIAG timing`, `DIAG flood` and storage lines;
   - `status` (callback maximum, `over_budget`, latency).
4. **Lifecycle cycles.** Run five SUSPEND/RESUME cycles, about 200 ms apart:

   ```sh
   python3 tools/roundie_elf.py --port "$PORT" suspend --instance N
   python3 tools/roundie_elf.py --port "$PORT" resume --instance N
   ```

   **Accept:**
   - RUNNING after each resume;
   - no restart;
   - the reclaim timers keep ticking. The stats `timers` counter rises
     between two `status` calls.
5. **Stop, unload and resources.**

   ```sh
   python3 tools/roundie_elf.py --port "$PORT" stop --instance N
   python3 tools/roundie_elf.py --port "$PORT" unload --instance N
   ```

   **Accept:**
   - the state reaches UNLOADED, not UNLOAD_BLOCKED;
   - `acquired = released + reclaimed`, with reclaimed > 0;
   - `alloc=0`;
   - `resources` equals the baseline;
   - `reclaim.bin` is left complete or absent, never partial.
6. **Repeat.** Repeat steps 2–5 ten times without a restart.

   **Accept:**
   - the same results every time;
   - free heap and PSRAM in `status` back to the baseline after each unload.
7. **Fault builds.** Install each fault build under its own ID, for example
   `org.roundie.rep4fault1`. Launch it, observe the result, then check
   `roundie_elf.py status`. After a restart, also run `tools/roundie_crash.py`
   (docs/crash-diagnostics.md).

   | Build | Fault at 500 ms | Expected (spec §8.5, V8) |
   |---|---|---|
   | 1 | One callback over the budget | Warning `Callback exceeded`, `over_budget` set; the instance keeps running and unloads cleanly |
   | 2 | Endless loop in a callback | Task watchdog restart (10 s); a crash record names the application (`origin app_*`); normal boot, the package is blocked (`launch-blocked-package`) until it is updated or removed |
   | 3 | Store to NULL | Panic and restart; crash record with `origin` in the application and the ELF digest; normal boot, the package is blocked |
   | 4 | Unbounded recursion | Stack-guard fault and restart; crash record `origin app_stack_overflow` (the limit was crossed in application code, docs/crash-diagnostics.md; corrected 2026-12-09 from `executor_stack_overflow` after the 1.85B run); normal boot, the package is blocked |
   | 5 | `start` returns an error | `error="callback-start-or-policy"`; unload with everything reclaimed; no restart |
   | 6 | Invalid arguments and forged handles | Every misuse refused (`DIAG ... PASS` lines); no restart |

8. **Boards.** Run steps 1–7 on the second board.

   **Accept:** the same verdicts. Measurements may differ; record them per
   board.

Record every result in docs/device-services.md §16 (T1–T11) with board,
firmware commit, date and the raw log. A step that needs a button, the touch
screen or a cable change stays PENDING until a person does it.
