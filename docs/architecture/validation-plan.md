# Validation plan

No soak, no 72 h run. One round of host tests and one short board smoke per stage.

## 1. Host (deterministic)

| Test | Covers |
|---|---|
| ordered-step logic with fake steps: all quiet, one never quiet, abort, restore order | stage 2 |
| failed OTA activation still allows a planned restart | R1 |
| restart during a continuous LittleFS write loop, about 200 times, reset reason checked (board) | R2 |
| settings persistence: restart right after a change; write fails once | F3, F27, F31 |
| network policy event table: both bits, stale attempt events, deadlines | ARCH-05, 06 (start from `evidence/repro/`) |
| network service with fake driver: sleep during init, failed deinit, netif retry | ARCH-02, 03, 08 |
| `time->now` with a huge `struct_size` | G1 |

## 2. Fault injection (development builds)

Participant never quiet; storage write error; codec start failure; `esp_wifi_deinit` failure; OTA BEGIN
while the radio starts; quarantine via existing `RE1 HOLD` then menu restart.

## 3. Board smoke per stage

REP4 once after stages that touch runtime or transitions; otherwise the steps of the touched service.
Sleep steps need the owner's approval each time. Hotspot steps need the owner's phone.
At the end of the migration: REP4 and the 10 minute all-services run.

## 4. Test criteria (owner approved 2026-12-30)

| Criterion | Rule | Proven to detect by |
|---|---|---|
| `boot_min >= 65536` | unchanged; `internal_min` of RS1 HEALTH read with `phase` 0 | unchanged |
| per-phase figures | `RS1 PHASE START`/`END` gives `phase_min`; during a phase `internal_min` and `psram_min` read 0; HEALTH also reports largest block, DMA free and largest, PSRAM | host test (`test_boot_guard`) |
| per owner and lifetime | after stop: SDK bytes 0, outstanding 0, core `leaked` 0, `dropped` 0; `ops` (DETACHED included) back to 0 within 10 s | injected orphan record, orphan slot and oversized completion (`test_rep4_core`, `test_rep4_events`), injected counters and a stuck operation in the runner (`test_run_rep4_diag`) |
| expected refusal vs loss | `rejected` counts this instance's ABI 4 core refusals (timers, subscriptions, operations, heap quota); `dropped` counts lost posts and completions since boot | same |
| global heap across cycles | kept: spread within 2,048 B in comparable states | existing |
| global heap trend | 20 or more cycles after warm-up: median free of the last third more than 192 B under the first third | injected 32 B per cycle and 100 B per 5 cycles leaks; one-time steps and noise pass |

Not covered: service-owned leases and sessions are not in `leaked` (holds are checked through `ack`, widgets
through UI STATUS); service `BUSY`/`LIMIT` results are not counted; leaks under about 15 B per cycle need a
longer series.

`CONFIG_HEAP_TASK_TRACKING` is not used (Interrupt WDT panic, `docs/internal-heap-audit.md` §6).
The frame-time limit is unchanged. Remaining criteria: [evidence/abi-tests.md](evidence/abi-tests.md) §4.

## 5. Board measurements still missing before stage 5

Face, app peak and sleep on current `eabi` (idle, record, play+record and REP4 were measured 2026-12-30); N1 with a real network; TLS with audio and alarm;
OTA and USB storage minima; `heap_caps_print_heap_info` at `app_main`. 1.75C stays unvalidated.

## 6. Stage 0 results (2026-12-30)

Board 1.85B, `rep` 0.3.284-stage0 built from `13bfef3`:

| Check | Result |
|---|---|
| RS1 HEALTH after boot | internal free 209,203 B, min 175,844 B, largest 131,072 B, DMA free 201,463 B |
| REP4 diag, 21 cycles | 87/87 PASS; trend stable (0 B over 20 samples); no `dropped` or `leaked` |
| Record and play inside a phase | `internal_min` and `psram_min` read 0; `phase_min` 189,803 B; `internal_min` after END 157,772 B |
| Core dump, `store` fault | decoded, 23,008 B, restart 0.14 s after the panic, no watchdog |
| Core dump, `stack` fault | decoded, 47,904 B, no watchdog |
| BootGuard | no Safe Mode, 0 failures; faulty application quarantined; `alloc_failed` 0 |

Figures on `rep` are 10 to 12 KB below `eabi` 0.3.278 because of the core dump
([crash-diagnostics.md](../crash-diagnostics.md)); stage 1 onwards compares with this baseline.
The lower `internal_min` after END than before the phase fits its definition (the sum of each heap's own
minimum, so a new low in one heap adds to an old low in another): INFERENCE from the IDF code.

Not verified, carried as open:

- the live `RS1 CRASH` frame after the panic (the stored copy and the boot log agree with it); query it in
  the stage 1 board run;
- the first-panic guard: neither case faulted during the dump, so a second panic never happened;
- a panic while an OTA confirmation is pending;
- the desktop, native and sanitizer test groups (no SDL3 in the cloud environment; CI runs them on a PR);
- `test_elf` and one `test_storage_layout` case fail in the cloud environment the same way on `52394dd`;
- 1.75C: built, not measured.

The independent review ran on `5d09fa4`; its fixes were not reviewed a second time.

## 7. Stage 1 results (2026-12-30)

`e1e5152`, 1.85B `rep` (`0.3.285-stage1`); logs in `trace-archive/stage1-e1e5152/` on the development host.

| Check | Result |
|---|---|
| boot | image VALID, internal free 209,107 B, minimum 175,748 B, largest 131,072 B, `alloc_failed` 0, no panic or WDT |
| R2: 400 software restarts, 200 of them 0.5-6.3 s into an `FSBENCH` 1 MiB LittleFS write | 0 anomalies, one boot each, BootGuard failures 0; 37 files on `/storage` with identical SHA-256 before and after |
| diagnostics, 1 cycle | 6/6 PASS (too short for the leak trend) |

`RS1 REBOOT` works only in Safe Mode, where the write is refused, so the restarts during writes used
`RS1 REQUEST` and returned with `CLEAR` and `REBOOT`.

In all 200 restarts during a write the storage writer did not park within 250 ms: `FSBENCH` writes without a
park point. The restart then relies on the shutdown handler of `main/restart.c`, which holds the flash lock and
waits for the chip (source reading; the handler is linked in the image and logs nothing, so the board run does
not show it directly). R2 stays a hypothesis: there was no control run without the handler.

Not verified, carried as open:

- restart during a package or face installation (same flash driver and lock, different writer);
- microphone off then menu Restart, and menu Restart with home loaded (need touch);
- the items of §6 not closed above, the live `RS1 CRASH` frame included.

## 8. Stage 3 (audio stop paths)

Stop, close and switch-off requests are read by the audio tasks on every chunk, so a control mutex timeout no
longer loses them; light sleep waits while a recording is open. No host harness exists for `audio.c` or
`capture.c`: these paths are build- and review-checked only.

Open:

- board: microphone off ends a running recording, sleep with a closing capture, alarm latency (250 ms);
- an alarm while the speaker is taken cuts the running tone or preempts the stream, then plays; only a
  diagnostic stream is waited for. It still depends on the GUI task, and its latency is unmeasured;
- the switch reads "Wyłączanie..." until the capture path is released (up to 1 s if the clocks stopped); a
  failed codec close is not detected (`esp_codec_dev_close` returns OK).

## 9. Board results for stages 2-3 (1.85B, `fe4bed3`, 2026-12-30)

PASS: boot, diagnostics 6/6, ten timed light sleeps (home face and with an application), one expected refusal by
an inhibitor, a sleep refused while a diagnostic recording was open (not retried), an alarm cutting the melody
(sound after 113 ms). Screen content after sleep was checked by status only.

Open:

- microphone switched off during a recording: not verified, the switch is reachable by touch only;
- single-sample spikes on capture channel 0 (value with the 10 low bits zero, 39-44 ms from the start, neighbours
  normal). Present before stages 2-4: 1 of 10 captures on `d87de1e`, 3 of 10 on `62163ca`, 5 of 10 on `fe4bed3`
  (too few to compare rates). Cause unknown; samples are not masked. Evidence: `trace-archive/mic-spike-st6/`
  on asgard;
- the alarm notification about 2 s after a deadline wake is the early wake margin (E4b, `docs/roadmap.md`).

## 10. Known capture spike: tone dependence (2026-12-30)

On `fe4bed3` the channel 0 spike of section 9 appeared in 5 of 10 captures with the diagnostic tone and in 0 of
10 without it (peaks 44-50). It goes with playback during a recording, not with recording alone. That the
playback path starting about 40 ms after the tone request causes it is a hypothesis.

## 11. Stage 5 (network), host results

N1 is merged with: one radio state published before the first driver call (ARCH-02), a failed teardown kept
as a fault and retried (ARCH-03), a lost link winning over an address and events checked against the attempt's
SSID (ARCH-05), an interface setup that can be repeated (ARCH-08), the N0 mbedTLS memory options (M1), and a
`network` step in the sleep and restart transitions. `tests/test_network_service.c` runs the real service with
a fake driver.

Open: radio smoke on a board (needs the owner's hotspot), memory floor with TLS and REP4, ARCH-06 leases and
deadlines (no caller until `http`). Stages 5 and 6 enter `eabi` together.

Stage 6: `OTA BEGIN` blocks the network and is refused (503, `network`) until the driver is removed; the block
lasts while an image is received, verified or ready (ARCH-04). The self-test threshold (16 KiB free) stays: a
liveness check, not the floor. Not verified on a board; no host harness runs `ota_diagnostics.c`.

Independent review of stages 5-6 (`01364c3..72775d1`): no P0/P1; the four P2 findings are fixed in `b1a1c27`
(OFF published during a fault recovery, RN1 switch stored before init, restarts outside the transitions, no
teardown retry while a block stayed set). For the hotspot smoke: stop time against the 3 s step and the host's
BEGIN retries, and how fast a missing access point ends a turn.

## 12. Stages 5-6 on the board (1.85B, `03b47cf`, 2026-12-30)

PASS: boot, diagnostics 6/6 and an OTA with no network stored; online 6.4 s after a request (rssi -84); the
switch off and on, also across a restart; five timed light sleeps (three online, two 10 ms after a connect
request), the radio off before each; `OTA BEGIN` with the radio online refused once (503 `network`), accepted on
the retry 0.2 s later, radio off until the new image was valid; a planned restart while online; no network name
or password in 324 log files.

Figures (internal heap, bytes): idle with a stored network free 184 195, min 150 700; radio on free 146 775,
min 113 020. Largest block: 131 072 before stage 5, 118 784 with no network stored, 94 208 after the boot
warm-up, 73 728 after the first connection (unchanged over five sessions), 65 536 lowest while connecting.

Open:

- floor with TLS and REP4 (row 5 of the migration plan) not measured, moved to the `http` work by the owner on
  2026-12-30, so that stages 5-6 could enter `eabi`: no TLS client exists before `http`, and
  REP4 did not run with the radio on;
- the warm-up does not keep the largest block whole. It leaves 28 allocations, 8 489 B (lwIP about 4 KB, the
  event loop about 3.7 KB); two of 84 B sit far above the rest (`esp_phy` init, `eloop_init`) and may be what
  splits the block (not confirmed). The further step at the first connection was not traced;
- with no access point the state is `failed` after 17.3 s: 15 s is the least an attempt lasts (section
  12.14.5), and the reason is not reported before leases exist (ARCH-06);
- reconnection after a lost link was not exercised on the board.

Evidence: `trace-archive/stage56-wifi-03b47cf/` on asgard.
