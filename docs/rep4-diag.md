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
quota), timing, oneshot, quota, storage, flood, then reclaim. In the reclaim
phase the application deliberately leaves allocations, timers and a storage
write open. Its `stop` callback leaves them open as well.

## Verified on the desktop (host, 2026-12-09)

These results come from the test
`test_desktop.DesktopRunTests.test_rep4_diagnostics_pass_and_reclaim`, run
under ASan/UBSan with real time:

- 28 PASS, 0 FAIL;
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

Before commit `9af66f3` the same flood delivered 78 of about 120 periods. The
third timer starved. The check `flood-every-period-counted` fails on the old
queue.

## Device procedure (PENDING: not run on hardware)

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

   PENDING: confirm on the board how to capture the log while the tools use
   the port.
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
   - `flood-every-period-counted PASS`.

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
   | 2 | Endless loop in a callback | Task watchdog restart (10 s); a crash record names the application; normal boot, no Safe Mode loop |
   | 3 | Store to NULL | Panic and restart; crash record with `origin` in the application and the ELF digest |
   | 4 | Unbounded recursion | Stack-guard fault and restart; crash record `origin executor_stack_overflow` |
   | 5 | `start` returns an error | `error="callback-start-or-policy"`; unload with everything reclaimed; no restart |
   | 6 | Invalid arguments and forged handles | Every misuse refused (`DIAG ... PASS` lines); no restart |

8. **Boards.** Run steps 1–7 on the second board.

   **Accept:** the same verdicts. Measurements may differ; record them per
   board.

Record every result in docs/device-services.md §16 (T1–T11) with board,
firmware commit, date and the raw log. A step that needs a button, the touch
screen or a cable change stays PENDING until a person does it.
