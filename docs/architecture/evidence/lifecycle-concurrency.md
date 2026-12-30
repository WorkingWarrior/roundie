# Roundie: lifecycle, system transitions and concurrency audit

Tree: `/home/user/roundie`, branch eabi, HEAD 52394dd (unchanged). IDF fff9895c. Network plug-in points: `/home/user/roundie-n1` d2c4f73.
Method: source reading, plus one host reproduction (F10, production `launcher.c` with stubs, built in a scratch directory, since removed). No firmware build, no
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
- Not read, or only skimmed: ui4.c, input4.c, power4.c, roundie_power/{lifecycle,inhibit}.c, boot_guard, launcher/render.c, gauge learning,
  most of the 1.75C board file. Absence of findings there means nothing.
- Timing figures (1.2 s, 250 ms, 5 s) are bounds from constants, not measurements.
- Suggested device checks: wake by one short tap with a valid RTC, time to first frame (F1); microphone off then Restart within 2 s (F3); a held
  storage/draw hold, then menu Restart (F4); RE1 RUN sent right after an unload (F10).
