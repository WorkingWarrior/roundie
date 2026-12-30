# Roundie: lifecycle, system transitions and concurrency audit

Tree: `/home/user/roundie`, branch eabi, HEAD 52394dd (unchanged). IDF fff9895c. Network plug-in points: `/home/user/roundie-n1` d2c4f73.
Method: source reading, plus one host reproduction (F10, production `launcher.c` with stubs, built in a scratch directory, since removed), and one of F24
(production `power.c`). Follow-up of the same audit: section 6 (F24-F32, file coverage, checklist). No firmware build, no
project test suite, no device run.

Labels: **VERIFIED** = follows from the source read (not a device observation unless stated); **INFERENCE** = reasoning over source with an
unproved step; **HYPOTHESIS** = possible cause, no evidence that it happened; **PENDING** = needs a device or a reproduction.
Severity: P0 = data loss, brick or crash in normal use; P1 = wrong user-visible result or no recovery without power-off; P2 = the rest.
Paths are relative to the tree. `pm` = `main/power_manager.c`, `pg` = `main/power_gui.c`, `io` = `main/io_worker.c`.

## 0. Result

- No P0 found. Two P1 (F3 lost settings, F4 no escalation from a quarantined unload). The rest are P2.
- The application lifecycle (ABI 4) is sound: linearised mailbox, generation-checked handles, holds with a bounded wait, quarantine rather
  than free. I tried to break it and did not succeed.
- The weak layer is above it: **system transitions**. Each has its own sequence, and none has an explicit BLOCK step except OTA. Admission is
  "sample busy(), then act" (F5), acknowledgements are sometimes ignored (restart park, N1 radio stop), and escalation exists on one path of several.
- Recommendation: one small contract and one coordinator in `system_worker`, built from what exists (section 3). No framework.

## 1. Findings

| ID | Sev | Kind | Label | Summary |
|---|---|---|---|---|
| F3 | P1 | ordinary | VERIFIED | Microphone switch and alarms are flushed only at the 5 s sample; restart does not flush; NVS failure is not retried |
| F4 | P1 | structural | VERIFIED (path), PENDING (frequency) | Quarantined unload blocks menu Restart, Safe Mode and storage mode for good |
| F1 | P2 | ordinary | VERIFIED | After wake the GUI and io_worker are released only after an RTC wait of up to about 1.2 s |
| F2 | P2 | ordinary | VERIFIED | One-shot `screen_request` is consumed and dropped in the sleep phases |
| F5 | P2 | structural | VERIFIED (window), PENDING (hit) | No BLOCK: an app may start between the last busy check and sleep or restart |
| F6 | P2 | ordinary | VERIFIED | io_worker park handshake can report a stale "parked" |
| F7 | P2 | structural | VERIFIED (source), INFERENCE (delay) | Work accepted late in the system_worker pass waits up to 5 s |
| F8 | P2 | ordinary | VERIFIED | SLEEP_PARK has no timeout; recovery in that phase leaves a 10 ms poll for ever |
| F9 | P2 | ordinary | VERIFIED | Sleep and restart both accepted; Safe Mode request not rolled back on NVS failure |
| F10 | P2 dev | ordinary | VERIFIED, reproduced on host | Launcher stuck in ERROR when the instance changes before it observed the unload |
| F11 | P2 | structural | VERIFIED (mechanism), HYPOTHESIS (as cause) | I2C bus lock without priority inheritance; a priority 1 owner |
| F12 | P2 | structural | VERIFIED (no retry), PENDING (trigger) | One transient codec-open error ends the audio session |
| F13 | P2 | ordinary | VERIFIED | Audio stop, close and mic-off fail silently when the mutex wait times out |
| F14 | P2 | ordinary | VERIFIED | Owner-gone check does not run while a stream plays |
| F15 | P2 | structural | VERIFIED / INFERENCE | Capture is not in sleep admission; alarm tone may be refused, and depends on the GUI task |
| F16 | P2 | ordinary | VERIFIED | Every delivered event wakes io_worker |
| F17 | P2 | ordinary | VERIFIED (unlocked), refuted as a live bug | OTA status copied without a lock |
| F18 | P2 | ordinary | VERIFIED | USB import: a request refused by a still active run is lost, the screen then waits without a deadline |
| F19 | P2 | ordinary | VERIFIED | Input is deaf for up to about 1.2 s before sleep |
| F20 | - | - | PENDING | QMI8658 0x8000: open; no recovery for a persistent fill |
| F21 | - | - | PENDING | LVGL panic after about 66 h: unexplained |
| F22 | P2 | structural | VERIFIED | N1: sleep continues when the radio did not stop; the OTA block is applied by the GUI loop |
| F23 | P2 | ordinary | VERIFIED | Deadline timer can be programmed from an older computation (self-heals in about 2 s) |
| F24 | P2 | ordinary | VERIFIED, reproduced on host | First BOOT press after a touch wake is ignored |
| F25 | P2 | structural | VERIFIED (path), HYPOTHESIS (trigger) | UI view not retired after a GUI stall: no later retry, launcher waits for ever |
| F26 | P2 | ordinary | VERIFIED | Refused `roundie_ui_destroy()` ignored: app that hit a UI error cannot reopen a view |
| F27 | P2 | ordinary | VERIFIED | Learned battery capacity lost on one I2C or NVS error |
| F28 | P2 | structural | VERIFIED (path), PENDING (hit) | Runtime Safe Mode during a frame copy leaks the frame's hold: instance quarantined |
| F29 | P2 | ordinary | VERIFIED | Unacknowledged alarm panel covers the runtime Safe Mode screen and cannot be dismissed |
| F30 | P2 | ordinary | VERIFIED | Watch face gallery shows a late preview for another entry |
| F31 | P2 | ordinary | VERIFIED | Watch face choice or settings lost: one-slot mailbox, request cleared before the write |
| F32 | P2 | ordinary | VERIFIED | One error in speaker start leaves audio off until reboot; partial init not undone |

### F3 P1 ordinary: settings lost on a restart
`microphone_switch()` (main/main.c:289-300) and `deadline_changed()` (:213) set a dirty flag and wake system_worker. The writers
`deadline_persist()` and `microphone_persist()` (:1065-1066) run only after `if (now < next_sample_us) continue` (:1048-1050), and only with the
board ready and outside recovery (:1055). The wake therefore does nothing.
1. t0: sample done, `next_sample_us = t0 + 5 s`. t0+1 s: user turns the microphone **off**.
2. t0+2 s: user picks Restart. `restart()` (pm:104-129) does planned_restart, 100 ms, park, `esp_restart()`. No flush.
3. The next boot loads the old NVS value: the microphone is **on**.
Every planned restart has the same gap (section 2.3). Alarms: the RTC table survives a software reset, so an alarm is lost only on power loss
within 5 s. Second defect: `atomic_exchange(dirty,false)` precedes the write (:221, :304) and the failure path only logs, so one NVS error loses
the setting. N1 copied both defects (`roundie_network_store_switch`, idf/service.c:374).
Refutation tried: a flush elsewhere (none found); io_worker park (does not cover these NVS writes).
Fix: run the writers before the sample gate, set dirty again on error, and flush in the common restart function.

### F4 P1 structural: UNLOAD_BLOCKED has no way out
`acknowledged()` (components/roundie_elf/manager.c:1194-1242) correctly quarantines memory while a hold is outstanding, with no limit.
`roundie_elf_busy()` stays true. Then:
- menu Restart and Safe Mode: `park_home()` for 3 s (pm:345), then `restart()` refuses "Zamknij aplikację" (pm:106), every time;
- storage mode: same gate; sleep: refused (APP); OTA BEGIN: refused ("app"); RS1 and RO1 restart: `roundie_recovery_restart_allowed()` false.
Only RS1 REQUEST escalates, after 3 s (main/recovery_diagnostics.c:179-191), and it needs USB. The same applies to an instance not started by
the launcher and to a detached storage write that never ends.
The watchdog does not help: a callback that never returns is caught by the TWDT, but in quarantine the executor keeps running and feeding.
The refusal itself is documented (docs/power-manager.md, "Power menu"), so this is a design gap rather than a coding slip.
The user is left with power-off. How often a hold leaks is unknown; none is recorded in the documents I read.
Fix: the forced path of RS1 REQUEST for every user-initiated restart. A restart is the correct recovery from quarantine.

### F1 P2 ordinary: slow release after wake (regression since aba3e2b)
`light_sleep()` calls `finish_sleep()` (pm:307, phase = RESUMED), then `reference_edge()` (pm:312), which polls the RTC up to 120 x 10 ms for a
change of second. The GUI waits with `portMAX_DELAY` (main/main.c:2240) and is woken only at the end of `roundie_power_worker_poll()`
(pm:432-434). `roundie_io_worker_resume()` (pm:414) also comes after. The comment at pm:308 ("After the GUI was released") is wrong.
Partial refutation, which is why this is not P1: `wake_disarm` restores the interrupts first (pm:276). A BOOT release (ANYEDGE) or a further
touch edge wakes the GUI early, and a due alarm wakes it through its esp_timer (main/main.c:156). A held or single short touch has no such
guarantee: the waking edge only sets `touch_irq_pending` (1_85b/board.c:986-989) and gives no semaphore. io_worker is always late.
The 17 ms figure in the documents predates this code. Expected on the device: up to about 1 s black after a short tap (PENDING).
Fix: `wake_tasks(false)` and `roundie_io_worker_resume()` before the drift measurement.

### F2 P2 ordinary: lost screen-on request
`roundie_power_gui_poll()` clears `screen_request` at pg:339-340 but acts on it only at pg:419-423. It returns earlier for PARKED (:355),
RESUMED (:393), recovery (:397) and PARK (:405, :416).
Sequence: phase SLEEP_PARK, finger still down; the battery sample or a due alarm requests SCREEN_ON; the GUI pass clears it and returns at :405;
the device sleeps with the screen dark. The alert object exists but is not visible until the next touch.
A flag is the wrong type here: this is desired *state*. Fix: clear only where it is applied, or let a pending ON cancel the sleep.

### F5 P2 structural: check, then act, without BLOCK
Sleep: `sleep_refusal(board,true)` (pm:391) is followed by `roundie_io_worker_park()` (pm:405, up to 250 ms) and is not repeated.
1. io_worker is in `roundie_packages_launch()` (components/roundie_packages/manager.c:540): `roundie_elf_busy()` is still false, and a pending
   launch is not part of `roundie_app_runtime_busy()` (main/app_runtime.c:70).
2. system_worker reads "not busy" and requests the park.
3. io_worker is past its last VFS call (digest/manifest work), so no park point is hit; it starts the instance, then parks.
4. The executor runs LOADING/create while `esp_light_sleep_start()` is called. The app sees a time jump; the GUI is parked, so a view
   transition times out after 1 s (roundie_app_ui/bridge.c:556-568) and the start may fail.
If the request arrives *during* the scan, io_worker parks inside it and finishes after wake; that case is safe. The window is therefore tens
of milliseconds at most. `restart()` has the same window (pm:106 to :128, 100 ms delay included) and ignores the park result (pm:127).
OTA does it right: `roundie_storage_claim_ota_try()` checks and claims under the io_step mutex.
Fix: generalise that claim into "transition in progress" and use it for sleep, restart and storage mode.

### F6 P2 ordinary: stale "parked"
io:132-137: after `park_requested` becomes false the task may be preempted (priority 1) before `parked = false`. A second `park()` in this gap
sets `park_requested`, reads the old `parked == true` (io:267) and returns true at once. io_worker either loops again (harmless) or has already
left the loop, clears `parked` and does one full pass, writes included, while the caller believes that it is parked.
Needs resume and park within one preemption, e.g. a sleep then an immediate restart command. Consequence: a write torn by restart; LittleFS
tolerates it. Fix: request/ack epoch counters.

### F7 P2 structural: accepted work waits for a heartbeat
system_worker computes `busy` before `poll_time_commands()` (main/main.c:1006-1036). Work accepted there does not shorten the next wait
(5 s when STABLE, or until the sample).
- RS1 REQUEST deferred restart: 3 s deadline, effective up to 5 s. docs/progress.md records 4.25 s, which fits (INFERENCE).
- RW1 commands are **not** affected: `roundie_power_command` ends with `wake_tasks(true)` (pm:772).
- Completion of an app teardown does not wake system_worker; the waiters poll at 10 ms only while `active`.
- A BEGIN that fails after the claim was granted (main/ota_diagnostics.c) keeps `ota_claimed` until the next pass, so launches are refused.
Fix: notify the worker on acceptance; release the claim on BEGIN failure at once.

### F8 P2 ordinary: SLEEP_PARK without a deadline
pg:399-406 waits for `dma_idle` and finger release without limit. Meanwhile sleep requests are refused and the worker polls at 10 ms (pm:429). A
stuck touch blocks sleep until it ends. If Safe Mode is entered in this phase, pg:395 runs first: `unbind_for_recovery()` sets board = NULL but
not the phase, and `power_worker_step` returns at pm:338. `active` stays true and system_worker runs every 10 ms until restart.
Fix: deadline with abort to IDLE; set the phase to IDLE in unbind.

### F9 P2 ordinary: overlapping requests, missing rollback
- `request_sleep()` (pg:168) checks the phase, not `command`; so a restart in its 3 s unload wait and a sleep are both accepted. The restart
  normally wins. Similarly the re-post at pm:347 may overwrite a newer command.
- `restart(true)`: `roundie_boot_enter_safe()` (pm:116) seals the RTC request before the NVS sync. On failure the user reads "not saved" and no
  restart follows, but the latch stays: Safe Mode is now active. No rollback.

### F10 P2 development only: launcher stuck (reproduced)
components/roundie_launcher/launcher.c:443-448: in `observing`, a changed `runtime.instance` sets ERROR and returns; `observing` is never cleared
and `generation` never updated. io_worker executes a queued line *before* `roundie_launcher_poll()` (io:233-239), so RE1 RUN right after the
previous instance unloaded reaches it. Host run of the production file:

    observed unload of 5, then 6 runs and unloads:  nav=LIST  refresh=0
    5 unloads and 6 starts between two polls:       nav=ERROR gen=5 refresh=259, unchanged after 50 polls

List, home and refresh are refused until reboot. Normal launches do not reach it, because the launcher itself starts them while not observing.
Fix: adopt the new instance, as in :428-441.

### F11 P2 structural: I2C bus arbitration
IDF creates `bus_lock_mux` as a *binary* semaphore (i2c_master.c:1101): no priority inheritance. `audio_in` lowers itself to priority 1 for the
codec open (components/roundie_audio/capture.c:169-171), a sequence of many register writes on the shared bus.
1. audio_in (1) takes the bus lock and is preempted by GUI (3), executor (2) or system_worker (4) work on its core.
2. motion (50 ms) or touch, RTC and gauge (100 ms) time out waiting for a bus that is electrically idle.
3. Effects: touch disabled for 5 s after one error (main/main.c:1539), RTC/gauge sample invalid, motion restart with backoff.
The hold per transfer is short, so a long preemption exactly inside one is needed. This is a possible source of ESP_ERR_TIMEOUT, **not** a proven
one. The lowered priority was deliberate (it keeps the open from starving others), so do not simply raise it. Measure first: log the bus owner
and the wait time on timeout. Separate NACK busy-waiting in the IDF is already known in the project.
HYPOTHESIS, lower: after a software timeout the ISR may still touch the caller's stack buffer before the interrupt is masked.

### F12 P2 structural: audio `end-unexpected`
Known (docs/roadmap.md:40): END_FAILED in REFEED after PAUSE, i.e. codec reopen or I2S write failed; the half-open codec was fixed.
Still in the code: any failure of `codec_open` ends the session with FAILED, with no retry (components/roundie_audio/audio.c:359-363), and each
PAUSE to START repeats a full register sequence over I2C. One lost transfer is thus a visible session failure.
Trigger PENDING (1 in 193 rounds earlier; not seen in 10 later cycles, which proves nothing). F11 as trigger is a HYPOTHESIS.
Suggestion: one bounded retry, still counted and logged; keep the first error code.

### F13 P2 ordinary: silent failure of stop operations
All audio control calls wait 50 ms for a mutex and return silently on timeout:
- `roundie_audio_stream_end` (audio.c:666): on SUSPEND the stream keeps playing. On STOP the owner check is a fallback, with F14's limit.
- `roundie_audio_stream_close` (:654): audio4 has set `finishing` already and returns OK; no later close is accepted
  (roundie_elf/audio4.c:314), so the session stays open until the app stops.
- `roundie_audio_capture_set_allowed(false)` (capture.c:359-374): the running recording continues although the switch shows **off**. The flag
  itself is only checked in open(). Privacy-relevant, though the mutex is normally held for microseconds, so probability is very low.
Fix: atomic stop requests that the audio tasks read on every chunk; the mutex then only protects data.

### F14 P2 ordinary: owner check outside the loop
`stream_check_owner()` runs once at entry of `stream_service()` (audio.c:343); the loop does not return while data plays. If the client vanished
without close, the ring (and the pause period) drains first. STOP calls `stream_end`, so this matters only together with F13.

### F15 P2 structural: admission and alarm gaps
- `sleep_refusal` considers audio output only. Capture closes asynchronously after unload; sleep may start while the ADC codec is still open
  (INFERENCE: the 1 s I2S read timeout then ends it as FAILED after wake).
- An alarm tone during another tone: `ESP_ERR_INVALID_STATE` (audio.c:450-471), logged only (main/main.c:202). Two alarms within 3 s: the second is
  silent. The alarm policy itself runs in the GUI loop, so a blocked GUI means no alarm sound (TWDT bounds it to 10 s).

### F16 P2 ordinary: needless io_worker wakes
`state(status.state)` after every callback (roundie_elf/manager.c:1411) notifies io_worker although nothing changed. A 100 Hz motion app causes up to
100 full passes per second (claim, runtime poll, import poll, launcher poll with status copies). Fix: wake only on a change.

### F17 P2: unlocked OTA status
`roundie_ota_status()` copies the struct without a lock while system_worker may write it; io_worker reads it in `admission_conditions()`. A torn read
could withdraw admission and stop a running app. Refuted in practice: the multi-field writes happen while no app is admitted.
Use `roundie_ota_snapshot()` anyway; it exists.

### F18 P2 ordinary: USB import
main/storage_import.c:273 consumes the request flag before `roundie_import_start()` may refuse it (a run is still active).
1. The host retakes the drive during a run; the GUI sends cancel; io_worker is inside one long VFS step.
2. The host ejects before that step ends: the GUI records `run_before_request` = the still active run and requests a new one.
3. io_worker takes the request, start is refused, then the old run is cancelled. No new run starts.
4. The GUI waits for `run > run_before_request` (storage_mode_screen.c:306) in IMPORTING, whose deadline is INT64_MAX (session.c).
The screen stays on "Sprawdzam folder Inbox" until the user presses Exit. Needs an eject within one step, so it is unlikely.
Refuted: a *cancel* lost by the clearing at :275-276. The GUI sends it only after WORKING is published, which is after the clearing.
The bus event queue drops the newest event when full (counted). A lost SUSPENDED disables the 20 s take-back until the 10 min idle exit.
Contained: leaving the mode is always a restart. Fix: clear the request only when start succeeded.

### F19 P2 ordinary: deaf before sleep
`wake_arm` disables the GPIO interrupts (1_85b/board.c:711-718), then `reference_edge` waits up to 1.2 s (pm:251-257) with the screen already dark. A
short press in that time does nothing. Fix: measure the reference before arming, then recheck `wake_source_active`.

### F22 P2 structural: how N1 plugs in
- `roundie_network_suspend(2000)` false logs "Sleeping with the radio still stopping" and sleeps anyway (roundie-n1 pm:420-426). REQUEST and BLOCK
  exist, but a missing ACK is ignored; there is no abort, although io_worker park just above aborts in the same case.
- `roundie_network_block(BLOCK_UPDATE, updating)` is called from the **GUI loop** (roundie-n1 main/main.c, after `roundie_update_screen`). The GUI
  thus relays a system decision, late by one GUI pass and not at all while it is parked. OTA BEGIN proceeds without waiting for the radio.
- No restart path stops the network explicitly. Probably harmless (INFERENCE: the IDF Wi-Fi shutdown handler runs in `esp_restart`).
Each new service adds one more hand-written step to `power_worker_step`; this is the best argument for section 3.

### F23 P2 ordinary: deadline timer order
`reschedule()` (roundie_elf/deadline4.c:38-49) computes the delay under the lock but programs the timer outside. Executor computes 10 h, is preempted;
another task arms 1 min and programs it; the executor then programs 10 h. `poll_due` is correct, and the GUI passes at least every 2 s unless its
deadline is infinite (main/main.c:2376), so normally the alarm is about 2 s late. With the screen off and an infinite wait it could be missed
until the next GUI wake (INFERENCE). Sleep is unaffected, since it reads the table. Fix: a serial, or program under a mutex.

### Known stability issues (part D)

| Issue | Status |
|---|---|
| F20 QMI8658 0x8000 (`gyro-rest`) | **PENDING.** Seen on all three axes for a whole first cycle (20 samples), with data-ready set. The stale-lock fix treats another symptom. 0 hits in 300 traced starts and 15 later cycles: not reproduced, not fixed. The driver restarts on a frozen stamp but only counts a fill (qmi8658.c:606-613). HYPOTHESIS: the gyro drive did not start after power-down exit. Suggest a bounded stop/start after N consecutive fill samples, still reported as an error, so it is not masked. |
| Audio `end-unexpected` | **PENDING**, see F12. |
| I2C timeouts | Several distinct mechanisms: NACK busy-wait (known), lock contention (F11), device auto-sleep (touch). Do not merge them. The past TWDT in `qmi8658_stop` was the stack-monitor livelock (c01b8d0), not I2C. |
| F21 LVGL LoadProhibited, about 66 h, 0.3.174 | **PENDING, unexplained.** docs/performance-tracing.md 11.3: heap corruption, undervoltage (2855 mV, SOC 0) or GUI stack are open hypotheses. The spinner-after-clean fix concerns code absent from 0.3.174. Stopping the background spinner removes the place where it surfaced, not the cause. The 72 h soak was abolished by the user on 2026-12-29 (docs/roadmap.md:24, :36, which record the risk as open), so no test covers it now. A core dump on panic would be the cheapest evidence. |
| Lifecycle/watchdog problems | Safe Mode depending on io_worker: fixed for RS1 REQUEST only; F4 is the remainder. Longest feed gaps 4.4-5.0 s against 10 s are the idle heartbeat. |

No evidence links these to one cause, and I do not suggest one.

### Suspicions examined and refuted
- Lost wake on GUI, io_worker or executor: deadline is computed before the take; binary semaphore/notification keeps the give.
- Mailbox STOP versus START: linearised under the lock. Storage DONE before publish: correct order. Late results: token/generation mismatch.
- UI transition timeout: the request stays pending, the same operation retries on the same serial, a different one is refused
  (bridge.c:537-548). This is a good model for idempotent retry.
- Draw frame freed while the GUI copies: hold acquired before use, refused after stop (draw4.c:103); frames freed only in `ended`.
- Motion subscription granted during a demand read: counted under `motion_lock`; lock order motion -> runtime is consistent.
- Package install: artifact rename, then selection rename; an interruption leaves an orphan, never a half-active version.
- `resume_signal` left over from an earlier resume: the loop rechecks the flag.
- Lock-order deadlock: none found among the locks I read; FreeRTOS calls are kept out of critical sections.

## 2. Ownership and paths

### 2.1 Services (part A)

| Service | Owner; start/stop | Admits / refuses | Stop ACK | On timeout | After the instance ends |
|---|---|---|---|---|---|
| Application Runtime | io_worker (policy), executor (state) | BootGuard STABLE, VALID image, OTA idle, no claim, not storage mode (app_runtime.c:41) | state UNLOADED | none at this level (F4) | nothing |
| ELF instance | `rep_executor`; launcher or RE1 requests | one instance; `caller_check` per call | holds == 0 | T_ack 200 ms, then quarantine | quarantined memory until the last release |
| GUI | main task, never stopped; parked for sleep | UI commands by generation; launcher needs `gui_ready` | phase PARKED; UI `completed` serial | PARK: none (F8). UI: 1 s, retryable | nothing: view destroyed |
| Audio Out | `audio` task, permanent | one session; system tone preempts | none to the runtime; `ended` callback | 50 ms mutex, silent (F13) | tail closes asynchronously; next open BUSY |
| Audio In | `audio_in`, per session | one session and mic switch | as Audio Out | as Audio Out | as Audio Out |
| Motion | `motion` task, demand-driven | one subscription | none (demand reread) | start/stop retried 100 ms to 1 s | sensor stops at next demand read |
| Storage | io_worker, sole owner | FIFO; claim against OTA | operation completion | none for a hung VFS call except the TWDT | **detached writes complete**; they count as busy |
| Power Manager | system_worker (action), GUI (screen policy) | phase IDLE, `sleep_refusal` | phases | 3 s app, 250 ms io, 1 s wake source; none for PARK | deadline/lease table |
| OTA | system_worker | claim, runtime idle, not Safe Mode | n/a | session timeouts 15 s / 300 s | n/a |
| USB storage | GUI task (session), TinyUSB, io_worker (import) | boot mode only | n/a | idle timers, then restart | n/a |

Reaction of services to STOP/SUSPEND/RESUME/UNLOAD: `roundie_elf_service_ops_t {stop, suspend, resume, released, ended}`. The hooks return void, so a
service cannot say "not yet". Correct for draw and motion (a hold or a reread covers it), weak for audio.
SUSPEND/RESUME is driven only by RE1 diagnostics. In production an app is **ended** for sleep, not suspended.
Late events: rejected by instance and handle generation in the runtime, by generation in the UI bridge, by stream generation in audio.

Partial init: audio init failure keeps the codec started and leaks a mutex/queue but refuses everything (benign). Capture failure means the service is
absent. io_worker start failure leads to Safe Mode. Executor objects are kept for a retry. Touch start cleans up. USB start has no rollback, but
its mode always ends in a restart. No harmful case found.

### 2.2 Paths (part B)

| Path | Decides | Blocks new work | Stop request and ACK | Commit | Failure |
|---|---|---|---|---|---|
| Light sleep | system_worker | **nothing** (F5) | launcher park -> UNLOADED (3 s); GUI PARK -> PARKED (no limit); io park (250 ms) | `esp_light_sleep_start` | `finish_sleep` with the refusal; home relaunched |
| Wake | hardware | - | - | phase RESUMED, GUI restores display, IDLE | display restore error: repaint; late release F1 |
| OTA | system_worker on RO1 | **claim** under io_step | refuses while busy, stops nothing | ACTIVATE, then restart; GUI self-test confirms | session timeout, BootGuard rollback |
| Restart (menu) | system_worker | nothing | app unload (3 s); io park, result ignored | `esp_restart` | refusal message; no escalation (F4) |
| Safe Mode | system_worker, or any fault site | latch | as restart; RS1 REQUEST forces after 3 s | RTC latch, NVS, restart | F9 |
| Storage mode enter | system_worker | nothing | as restart | RTC one-shot request, restart | refusal message |
| Storage mode leave | GUI task | n/a | refuses during a package transaction | planned restart, no io park | retried by the user or by timer |
| App start | launcher/io_worker | `launch_pending` (invisible to busy(), F5) | - | `roundie_elf_start` | RESULT state |
| App stop | launcher, deadline, error | handles closed, STOPPING | holds, T_ack | destroy, free, UNLOADED | quarantine |

### 2.3 Restarts are not one path
`esp_restart()` has 8 planned call sites: pm:128, pm:183; recovery_diagnostics.c:173, 190, 663; ota_diagnostics.c:254; main.c:775 (development);
storage_mode_screen.c:377. They differ in busy check, NVS flush (none), delay, io park (absent in the last two) and escalation. The fault sites in
main.c (LCD, watchdog feed) restart directly, which is right.

### 2.4 Does the GUI make admission decisions?
Mostly no: `sleep_refusal`, claims and runtime admission are outside it. But it *gates* or relays system transitions in six places: `gui_ready` for
launches; the unbounded PARK; OTA confirmation (intended health check); alarm firing; the storage mode exit restart; and in N1 the radio block
during an update. The last three are policy in the wrong task. The GUI should report facts and apply states.

## 3. Recommendation: one minimal contract

Yes, one is needed, for **system transitions**, not for the app ABI, which should stay as it is.

    typedef struct {
        const char *name;
        void (*block)(uint32_t epoch, transition_t t); /* refuse new work; idempotent; must not wait */
        bool (*quiet)(uint32_t epoch);                 /* state query: true = acknowledged */
        void (*unblock)(uint32_t epoch);               /* abort or resume; idempotent */
        uint32_t deadline_ms;
        bool required;                                 /* sleep aborts if not quiet; restart proceeds */
    } participant_t;

Rules: only system_worker coordinates; one transition at a time (replaces `phase`+`command`, F9); participants wake system_worker when quiet (F7).

| Step | Existing mechanism to reuse |
|---|---|
| REQUEST | `roundie_power_command`, `request_sleep`, RS1/RO1 post to one slot |
| BLOCK | the OTA claim generalised to a transition owner, read by launcher admit, `roundie_app_runtime_allowed` and packages |
| QUIESCE | launcher park -> ELF UNLOAD; audio/capture stop flags; `network_block`; GUI PARK; then io_worker park **last** |
| ACK | UNLOADED, PARKED, io park epoch, `radio_on == false`; an audio "closed" state (missing today) |
| COMMIT | recheck once, flush settings (F3), then sleep or the single `system_restart(reason)` |
| ABORT/RESTORE | `finish_sleep`, `io_worker_resume`, `resume_home`, `network_resume`, in reverse order |

Timeout policy, the part missing today: sleep -> ABORT; user restart, Safe Mode, storage mode -> FORCE after the deadline (F4); OTA -> REFUSE.
Not recommended: a generic service manager, a state machine per service, a message bus, or routing app events through this.

Order of work: (1) F3, F1, F2, F8, F10, each a few lines; (2) `system_restart()` with flush and forced deadline, replacing the planned sites (F4, F9);
(3) transition claim (F5, F6, F7); (4) participants for audio and network before N1 is merged (F13, F15, F22).

## 4. Concurrency classification (part C)

| Class | Correct primitive | Where it is right | Where it is mixed up |
|---|---|---|---|
| Signalling "there is work" | notification/binary semaphore; may coalesce | GUI wake, io_worker, motion, executor | F16 (signal without work), F7 (work without signal) |
| Current state | snapshot under lock, serial/epoch | motion latest, UI shadow, launcher status, claims | F2 (one-shot flag for a state), F6 (bool ack without epoch), F17 |
| Ordered history | queue with sequence and loss count | UI commands (refuse when full), trace rings | USB bus events (drop newest, F18) |
| Exactly once | token + reserved terminal record | storage/audio operation completions, deadline fire + acknowledge | dirty flags cleared before success (F3) |

- **Overload:** UI queue refuses and counts by cause; io queue answers BUSY; app stream events coalesce, terminal records have reserved space;
  capture ring drops the new chunk and counts it. All reasonable. Only USB events lose information silently to the session.
- **Unbounded waits:** GUI parked (`portMAX_DELAY`, unsubscribed from the TWDT, so a system_worker failure is caught only by that worker's own
  watchdog); audio `stream_mutex` in the audio task (short holders); SLEEP_PARK; quarantine. Only the last two lack a bound in practice.
- **Polling:** 10 ms worker loop in sleep phases (acceptable, short), io park 1 tick, N1 suspend; F8 makes one permanent.
- **Priority inversion:** I2C lock (F11). FreeRTOS mutexes inherit; critical sections are short.
- **Cross-core:** shared state read uses locks or atomics except F17 and storage4's diagnostic `slowest`.
- **Buffer lifetime:** holds for frames; storage and audio copy into system memory; no app pointer retained by a service found.
- **Cancellation:** storage cancel versus complete is token-safe; audio cancel is best effort (F13).

## 5. Limits
- `managed_components` is absent: statements about LVGL and esp_codec_dev internals rest on project documents.
- File coverage, including what was not read: section 6.3. Absence of findings in unread files means nothing.
- Timing figures (1.2 s, 250 ms, 5 s) are bounds from constants, not measurements.
- Suggested device checks: wake by one short tap with a valid RTC, time to first frame (F1); microphone off then Restart within 2 s (F3); a held
  storage/draw hold, then menu Restart (F4); RE1 RUN sent right after an unload (F10).

## 6. Follow-up

Labels as above. All of it is source reading, except the host run named in F24. Nothing here was observed on a device.

### 6.1 New findings

#### F24 P2 ordinary: first BOOT press after a touch wake is ignored (reproduced on host)
`roundie_power_woke()` (components/roundie_power/power.c:145-162) sets `button_armed = !user_wake`. Every user wake is treated as "maybe BOOT".
1. Sleep; wake by **touch**; BOOT was never low. `button_armed = false`, `button_low = false`.
2. User presses BOOT. `button_pressed()` (:44-63) debounces it and returns `button_armed`, which is false. Nothing happens.
3. Only the release arms the button. The second press opens the menu.
Host run with production `power.c`: before sleep press -> action 3 (menu); after a touch wake 1st press -> 0, 2nd press -> 3.
The same applies to an aborted sleep that ends as a user wake (pm:400, :410). `tests/test_power.c` covers only a held BOOT, so it does not
contradict this. It is the same defect that M8-B fixed for the timer wake. Fix: arm when BOOT reads high at resume.

#### F25 P2 structural: UI view not retired, no later retry
`ui4_stopped()` and `ui4_ended()` (components/roundie_elf/ui4.c:108-148) try DESTROY 5 times each, about 1 s per try. After that `ui4_ended()`
only logs "view not retired", and the instance still becomes UNLOADED. `roundie_ui_retire()` has one caller, `retire_locked()` (ui4.c:65), run
only from view_open, stopped and ended. If the GUI finishes later, nobody retires: `ui.generation` stays non-zero, and launcher.c:466-468
requires 0 to leave `observing`. No application starts until reboot.
Trigger: a GUI stall of about 10 s in total. An in-flight HIDE/SHOW shortens it, because `roundie_ui_transition()` then refuses at once
(components/roundie_app_ui/bridge.c, `transition != operation`), so 5 tries take 100 ms; but that needs a preceding suspend/resume that timed out.
The GUI's TWDT (10 s) normally ends such a stall first. So this is a missing recovery, not a likely fault.
Fix: retire from the GUI's destroy completion, or retry from the worker while `ui.closing`.

#### F26 P2 ordinary: refused destroy ignored
`sync_locked()` (ui4.c:54-60) sets `ui.closing = true` and drops the result of `roundie_ui_destroy()`. The bridge refuses it when
`status.error != 0` or a transition is in flight (bridge.c:245-257, :512-528).
Sequence: an LVGL allocation fails -> bridge error -> the app closes its view to recover -> destroy refused -> the view stays on screen and
view_open returns BUSY until the app ends. `ui4_stopped()` then cleans up correctly. Fix: allow destroy in the error state; set `closing` on success.

#### F27 P2 ordinary: learned capacity lost on one error
`save_learned()` (main/gauge_learning_service.c:129-167) runs only on the UPDATED edge (:262). A failed `roundie_board_gauge_capacity_read()` (:133)
or NVS write (:150-157) is logged and not retried, and a failed write also uses up the save limit (:159, deliberate). Learning needs a full
discharge cycle, so the loss is expensive. Same class as F3: the exactly-once event is consumed before success. Fix: keep a `save_due` flag.

#### F28 P2 structural: Safe Mode entered during a frame copy
1. An app with a full-view canvas submits. `view_present()` takes the frame (hold acquired, draw4.c `roundie_elf_draw4_take`) and starts GDMA
   (components/roundie_launcher/render.c:693-697). The hold is released only by `view_copy_finish()` in a later pump (:656-661) or `view_delete()`.
2. Before that pump, Safe Mode becomes active (display fault main/main.c:2249, BootGuard persistence error persistence.c:223-230).
3. `roundie_launcher_gui_pump(true)` returns early (render.c:1023-1036) and sets `disabled`. Nothing calls `view_copy_finish()` again.
4. The app is stopped, the hold stays, 200 ms later UNLOAD_BLOCKED. By F4, OTA BEGIN and the ordinary restart are then refused ("app") in
   exactly the mode meant for recovery; RS1 REQUEST escalates after 3 s.
The window is one PSRAM copy per frame (duration PENDING). Rectangles copied with memcpy are not affected. Fix: call `view_delete()` before `disabled = true`.

#### F29 P2 ordinary: alarm panel over the Safe Mode screen
`alarm_panel` is opaque, 360x360, on the top layer (render.c:584-592). In Safe Mode `alarm_pump()` is not called (:1016), and the safe branch
hides the strips, quick settings and pill but not the panel (:1023-1031). main/main.c:2267-2277 disables LVGL input and cleans only the active
screen. If an alarm is on screen when Safe Mode starts at run time, the recovery screen stays hidden and OK does not work until reboot.
Fix: `alarm_hide()` in the safe branch.

#### F30 P2 ordinary: late preview
`gallery_preview()` (components/roundie_watchface/gui.c:272-290) posts a request for face A. The user moves on to an entry that needs no load: the
system face (:279-282) or the current face (:275-278). A's offer arrives later; `apply_offer()` (:477-510) checks only that the gallery is open, so A
is shown under the other name. "Ustaw" then answers "Niedostepna" because `current_id()` differs (:305-309). Nothing wrong is stored.
Fix: ignore a preview whose id is not `gallery_id(gallery_index)`.

#### F31 P2 ordinary: watch face choice lost
- `report` has one slot (components/roundie_watchface/store.c:47-53, :825-835), and a SELECT success is a terminal event. `roundie_watchface_poll()` samples
  the slot (:741-746), then may load a preview. If the GUI reports SELECT success during the load and then the preview's result before the next poll, the
  first is overwritten and the face is not persisted: shown now, gone after reboot. Needs a PC-side select while someone browses the gallery.
- `persist()` (:710-727) and the settings write (:769-771) clear the request first; a failed write is not retried (as F3).
- `settings_request` (:58-63) has one slot without a key: a change on face B replaces an unsaved change on face A.
- `start()` (:429-448) sets `started = true` before mkdir and preference read: one error there means the system face for the whole boot. The
  comment calls this deliberate for a corrupt face; for a transient error it is a side effect.
- `.rwf` transfer is not part of `roundie_app_runtime_busy()` (main/app_runtime.c:70-73), so sleep or restart may cut it. Harmless: rename commits.

#### F32 P2 ordinary: speaker partial init
`roundie_board_speaker_start()` on the 1.75C stores `board->codec_control` (board.c:755) before the later steps. If one fails (:759-784) it
deletes the I2S channel but not the control, data, gpio or codec objects. Any retry is refused as "already started" (:702-705), and
`roundie_audio_init()` (components/roundie_audio/audio.c:473-498) is attempted once. The 1.85B has the same order (:744, :806). One failure while the
codec is created at boot therefore means no sound, alarms included, until reboot. The header comment ("nothing here is torn down") shows
it is known; the missing retry is the gap. How `es8311_codec_new()` reacts to an I2C error: PENDING (source absent).

#### Refinements and minor notes
- F9: after a failed `roundie_boot_persistence_sync()` (components/roundie_boot_guard/persistence.c:223-230) persistence stays off for that boot (:215), so one NVS error
  puts a running system in Safe Mode until reboot. Conservative by design, but there is no second attempt.
- OTA: BEGIN verifies both slots inside system_worker (components/roundie_ota/ota.c:74-87, :205), blocking it (duration PENDING). `last_activity_us` is the previous
  tick's time (:243), so the 15 s session timeout is shorter by that amount. Refusals before :216 do not set `last_error`.
- render.c:618-649: if GDMA does not finish in 1 s, the view buffer is kept but the frame's hold is released while DMA may still read the frame; a late completion
  could also mark the next copy as done (:485). HYPOTHESIS, needs a hung GDMA.
- render.c:69-72: if the recording indicator cannot be allocated, recording continues without it until a later pump succeeds. Privacy, not lifecycle.

#### Examined and refuted in the follow-up
- `roundie_storage_available()` returns false on a 100 ms lock timeout (storage.c:32), which would withdraw admission from a running app. In the
  calls I traced, status and capacity are both called from system_worker, so there is no contention. INFERENCE; dev benches were not traced.
- input4 suspend/lift race, power4 lease lock order and stale handles, inhibit generations, lifecycle.c, claim.c, bounded_io, io_forward, boot_guard trial
  token and rollback mismatch: no defect found.
- Watch face ownership (current/original/pending, gui.c:139-154), park and hide with an open gallery, failed activation with rollback to the old face
  (host.c:187-230), `.rwf` install (tmp, digest twice, rename): no defect found.
- 1.75C wake arm/disarm (board.c:625-688): the touch edge lost while armed is sampled before the interrupt is restored; correct by source.

### 6.2 Owner's checklist: what is NOT verified

Common to every row: no device run, so all timings and all real STOP/SUSPEND/RESUME/UNLOAD behaviour are PENDING. SUSPEND/RESUME are driven only by
the RE1 diagnostic as far as I found. An item not listed was checked in source only (section 2.1, 6.1).

| Service | Not verified (all PENDING) | Reason |
|---|---|---|
| Application Runtime | timeout: a native callback that never returns; recovery: from quarantine (F4); late events: queue internals after unload | TWDT path not run; hold leak never provoked; rep4_events.c, rep4_handles.c and rep4_core.c:1-149 not read |
| ELF | partial init and rollback of a failed load; unload freeing every section; guard re-arm after light sleep; crash record | loader.c, validate*.c, crash.c, crash_target.c not read; executor_stack.c read in part |
| GUI | ends / ack of LVGL teardown; partial init of a widget tree; recovery from F25; owner of LVGL objects after delete | LVGL source absent; app_ui/render.c, display4*.c, draw4_state.c not read; F21 unexplained |
| Audio Out | stop: DMA and amplifier really silent; partial init and rollback of the codec; timeout inside a codec write; tone path end | esp_codec_dev absent; tone.c not read; audio.c:736-815 not read |
| Audio In | stop: ES7210 and RX DMA off; partial init; survives instance: capture close after UNLOAD on a device; late chunks | esp_codec_dev absent; audio_in4_state.c not read, audio_in4.c read in part; on the 1.75C there is no capture (board.c:793) |
| Motion | recovery from a persistent FIFO/status fault (F20); accepts/late events in the sampler; resume after light sleep | motion4_state.c, motion_sampler.c not read; needs the sensor |
| Storage | ends: longest detached write; timeout: none seen for a hung Flash operation; recovery after power loss mid-rename | needs Flash measurements and a power-cut test; LittleFS source absent |
| Power Manager | ack: park with a non-home app open; rollback when `esp_light_sleep_start()` is refused; wake sources on the 1.75C; F1, F24 on a device | docs/power-manager.md itself lists some of these as unverified; no board |
| OTA | recovery: bootloader rollback after a failed trial; power loss in ACTIVATE; block time of BEGIN; timeout with a stalled host | needs a device; IDF OTA internals not read |
| USB Storage | start/stop: TinyUSB install and teardown; ends: host cache flushed at eject or cable pull; partial init rollback; import resume after reset | TinyUSB source absent; roundie_storage_mode/import.c not read; needs a host |

### 6.3 File coverage

"Fully" = every line was printed and read; it does not mean proved. Paths under `components/roundie_*` are shortened to the part after `roundie_`.

| File | Read |
|---|---|
| main/{power_manager, power_gui, io_worker, app_runtime, storage_usb, storage_import, gauge_learning_service}.c | fully |
| launcher/{launcher, render}.c | fully |
| elf/{executor, storage4, audio4, audio4_state, motion4, input4, input4_state, power4, power4_lease, power4_state, ui4, ui4_state}.c | fully |
| power/{power, lifecycle, inhibit}.c | fully |
| boot_guard/{boot_guard, diagnostics, persistence, history}.c | fully |
| storage/{storage, claim, bounded_io, io_forward}.c; ota/{ota, ota_protocol}.c | fully |
| audio/{stream, capture}.c; app_ui/bridge.c; storage_mode/{storage_mode, session}.c | fully |
| watchface/{gui, store, host}.c | fully |
| board/{gauge_learning, gauge_restore, qmi8658}.c; board/boards/..1_75c/{board, board_logic}.c | fully |
| main/main.c (2395) | partially: 60-640, 760-1620, 1828-end |
| main/ota_diagnostics.c (256), recovery_diagnostics.c (665), storage_mode_screen.c (378) | partially: from 60; all but 549-559; from 100 |
| main/storage_diagnostics.c (223), storage_bench.c (787), package_diagnostics.c (318), elf_diagnostics.c (726) | partially: searched and excerpts only |
| elf/manager.c (1620) | partially: lifecycle, holds, events, control; not every line |
| elf/rep4_core.c (819), audio_in4.c (359), draw4.c (653), deadline4.c (315) | partially: from 150; 30-256; 60-425; from 20 |
| elf/idf/executor_stack.c (453); audio/audio.c (815); packages/manager.c (710) | partially: 100-260; 1-735; from 330 |
| board/boards/..1_85b/board.c (1321) | partially: 440-560 and 802-950 not in full |
| elf/{crash, deadline4_state, dispatch_hist, display4, display4_state, draw4_state, audio_in4_state, log_ring, motion4_state, motion_sampler, random4, random4_state, rep4_events, rep4_handles, rep4_struct, validate, validate_x86_64}.c, elf/idf/{loader, crash_target}.c | not |
| app_ui/render.c; audio/tone.c; storage_mode/import.c; packages/{format, resource_read, resources}.c | not |
| watchface/{format, declarative, fallback, text}.c | not |
| board/{rtc_time, i2c_twdt_dump, p0_alloca_stress, p0_guard_probe}.c; ..1_85b/{bq27220_config, lcd_init_tables, sensor_codec}.c | not |
| main/{audio_diagnostics, clock_diagnostic, display_scale, face_diagnostics, gauge_diagnostics, gui_diagnostics, heap_audit, input_latency, memory_probe, stall_probe, update_screen, watchdog_gap}.c | not |
| managed_components (LVGL, esp_codec_dev, TinyUSB, LittleFS) | not: absent from the tree |
| esp-idf i2c_master.c; roundie-n1 (diff of power_manager.c and main.c, idf/service.c 374-480) | partially |
