# Audit A0.7 (ABI 4) / A0.8 (tests, acceptance) — roundie @52394dd (branch eabi), read-only

Labels: VERIFIED (code/test read or run) / DECISION (recorded project/user decision) / INFERENCE / HYPOTHESIS / PENDING.
Paths: E=components/roundie_elf, M=E/manager.c. No board used; nothing in the repo was changed.

## 0. Verdict
- No P0 (no memory-safety or unload-safety defect found by reading; host teardown suite could NOT be run here, see §6).
- ABI 4 core shape is sound (zero imports, run-time tables, handles, one terminal event, copy-in, lent frames). Not yet fit to freeze:
  unreported limits, two unused layers (revocation, majors), a data-struct rule violation, stale host tools, and several acceptance checks that cannot fail.

## 1. Findings by priority
P1-1 Limits are not predictable. Unreported in rep_limits_t (VERIFIED):
  - subscriptions: REP4_SUB_SLOTS 8 (E/rep4_core.h:100), global. There are exactly 8 subscription users: ui view (ui4.c:239), draw
    canvas (draw4.c:321), input (input4.c:130), motion (motion4.c:141), power (power4.c:225), display (display4.c:96), audio_out
    (audio4.c:336), audio_in (audio_in4.c:342). A UI view and a canvas consume sub slots too. Zero margin: a second handle on any topic,
    or one new subscribable service (settings, network, time), can end in REP_ERR_LIMIT. Already noted in architecture-conformance S1.
  - "max_operations"=32 is really the pool of event records shared by operations + timers + subscriptions (rep4_core.c rep4_events_reserve
    in timer_start/sub_open/op_submit). The advertised number is not the number of operations available.
  - storage: 4 job slots across instances, held until the handle is closed (manager_private.h:54; storage4.c JOB_DONE). DETACHED writes of
    the previous instance occupy them; the next instance gets REP_ERR_BUSY.
  - image: file 64 KiB, code 16 KiB, data 16 KiB (E/include/roundie_elf_validate.h:6-8); resource PSRAM 192 KiB, 8 load slots (draw4.c).
  - launch: refused unless internal_free >= 49152 although image, heap and frames are PSRAM (E/idf/loader.c reserve). Documented as the
    likely cause of refused launches (docs/internal-heap-audit.md §9.2). Desktop reserve returns true, so this is untested there.
P1-2 Future services. 16 KiB code / 16 KiB data / 4 KiB heap quota (Kconfig.projbuild:28-31) rule out an in-app MP3 decoder or TLS/HTTP
  parsing (INFERENCE from sizes). HTTP 1.0 design (docs/device-services.md §12.14.3) is one op, whole response <=64 KiB buffered, completion
  only: no progress, no streaming. So network audio/MP3 must be a system "media" service (specified only, no header). PCM audio_out: 16 KiB
  ring = 85 ms at 48 kHz stereo (roundie_audio.h:15), state events only on phase change (no low-water event), app timer floor 50 ms:
  ~35 ms margin (INFERENCE; no measurement of an app streaming at 48k stereo found). Decide before freeze: low-water event + limits per app class.
P1-3 Acceptance checks that cannot fail (VERIFIED). events_dropped is forced 0 (M:333); events_rejected is never written;
  budget queue_peak/dropped/coalesced/rejected/discarded are never written (M:1038-1053 only writes callbacks/buckets/max/latency).
  endurance.py:413-415 criterion "no executor rejection, drop" (CRITERIA "integrity") therefore tests only over_budget.
P1-4 Stale host tools give false results (VERIFIED): tools/roundie_elf.py:114 rejects status queue>8 as "malformed" but queue_depth is
  now pending records of 32 (M:324-332); tools/roundie_budget.py:18,29 assumes capacity 8 (field is always 0).
P1-5 Unload-memory evidence covers almost nothing (§4 C1, C9): only the rep4_diag step compares memory; accounting counters exclude draw frames,
  resource buffers, storage job data, UI widgets, audio stream.

P2 (contract/cleanliness):
P2-1 rep_draw_frame_t carries `void *pixels` (include/rep/rep4_draw.h) and asserts size 24+sizeof(void*), against device-services §4.2
     "a data struct never contains a pointer". Make it an out-parameter or reclassify as native struct.
P2-2 Majors cannot be registered: roundie_elf_service_add hardcodes major 1 and refuses a second entry per ID; SERVICES4_MAX = one per ID
     (M, service_add). The manifest major ranges / §3 major coexistence have no implementation. No compat required => delete ranges or add a major arg.
P2-3 Revocation/expiry is specified but not implemented: rep4_handles_revoke has no production caller, so REP4_SLOT_REVOKED/EXPIRED,
     REP_HANDLE_REVOKED/EXPIRED and handle_status reasons never occur; audio/lease use completion + UNAVAILABLE instead. Permission states
     DENIED_BY_USER / DISABLED_GLOBALLY are never produced (grep in E: none). Either implement (mic switch needs it) or remove.
P2-4 UNLOAD_BLOCKED has no restart (docs §8.4 step 6 says "scheduled"; same section says PENDING): launches refused until manual reboot.
P2-5 roundie_packages depends on roundie_elf internals and binds per-launch globals (draw4_bind_resources, packages/manager.c:568-576;
     storage4_bind/deadline4_bind, main/app_runtime.c:221-222) before roundie_elf_start. Safe today because launch admission rejects a busy
     runtime (admitted(), packages/manager.c:37) — INFERENCE; a launch descriptor passed with the image would make it safe by construction.
P2-6 audio_out describe() reports prebuffer_ms 100 while audio.c:605-607 clamps to 8 KiB (42 ms at 48k stereo).
P2-7 Docs stale/contradictory: docs/app-abi.md is entirely ABI 1 and still says "ABI 1–3 below remain unchanged"; device-services §3.7/§3.8
     say ABI 1–3 still execute; §2 baseline cites removed code; DECISION in the task: no compat required.

## 2. A0.7 answers
Simple enough? Mostly. core v1 = 12 functions; one 64 B event; status space single. Excess for an unfrozen ABI with no compat duty:
  three-level versioning (major range + minor + struct_size + REP_HAS + feature bits), five permission states of which 3 are used,
  reserved event kinds 1,2,3,5, REP_EVENT_F_DROPPED / `dropped` / event_queue_capacity(=0), REVOKED/EXPIRED. Keep struct_size+minor; cut the rest.
Leaks of implementation details (VERIFIED):
  - ui = facade over the ABI 3 widget bridge: 7 widgets, one of each "system geometry" widget per view, 95-byte text, v1/v2 request split
    inside ui4_state.c, constants "keep the ABI 3 values" (ui4_state.c:5).
  - view and canvas handles are core subscriptions (shared scarce pool, P1-1).
  - callback stack is a legal argument only between callback entry and service frame (M callback_stack) — documented, acceptable.
  - limits.max_operations = dispatcher record array size.
  - timer floor 50 ms default.
Forced copies/allocations:
  - storage write: app->malloc copy (required by DETACHED, DECISION §10.1). Read: worker malloc(job->length) even if the file is shorter,
    then copy on result() (storage4.c run_read). malloc <= 4 KiB lands in internal RAM under default SPIRAM_MALLOC_ALWAYSINTERNAL
    (INFERENCE: generated sdkconfig absent).
  - audio: app->ring copy (fine).
  - draw CANVAS widget: frame (PSRAM) -> canvas buffer memcpy (roundie_app_ui/render.c:528-550) -> LVGL draw buffer -> panel; plus the
    third W*H*2 buffer per canvas widget. Whole-view canvas path goes through launcher render (different path).
  - core alloc: one heap block + 16 B header each; fine at 4 KiB.
App vs system ownership: clear and good (borrowed / submitted / lent, §10.1; VERIFIED storage4.c copies name, data, directory; draw frames
  freed only in `ended`, after holds: draw4.c draw4_ended; GUI take under hold, refused once stopping). Weak spot: results of operations
  stay system-owned until handle_close (documented).
Teardown always safe? For SDK-path use: yes by reading. LP1 closes handles before on_stop (M stop_lifecycle), all workers hold copies,
  holds gate on_destroy and free, ids never reused. Limits: no forced unload (non-returning callback -> TWDT restart; DECISION §8.5);
  native code can corrupt anything (DECISION). ui4 stop/ended waits on the GUI up to ~5 s each on the executor (5 x 1 s, ui4.c transition,
  bridge.c:556); both may run in one step = ~10 s = TWDT timeout when the GUI is stuck (INFERENCE; GUI TWDT would fire too).
  A failed view retirement makes later view_open BUSY until a retry succeeds.
DETACHED independent? Yes. ops table is global, rep4_core_begin does not clear it, finish on DETACHED frees the slot (rep4_core.c
  op_finish), storage FIFO across instances, restart/OTA/sleep wait on storage4_pending (app_runtime.c). Costs: occupies next instance's
  quota (P1-1); failures only logged; detached audio session is ended asynchronously -> next open may be BUSY briefly (INFERENCE).
Limits predictable? No — P1-1. Also placeholders pending F8.
Future services without rework?
  - settings (read-only state+events): fits; needs a ninth sub slot (P1-1).
  - HTTP: fits the operation model for small requests; 24 B completion + result read ok. Streaming/progress: does not fit (op is single
    completion; no stream class since X1 DECISION). Needs session + state record + pull read() like audio_in: additive, but not designed.
  - audio streaming / MP3: PCM path exists; decoder must be system-side (P1-2).
  - adding a service touches M's static table, manager_private.h, two composition roots, CMake + meson (~7 places; recorded in
    architecture-conformance §12). manager special-cases power4_begin; hooks lack on_begin; draw4<->ui4 call each other directly.
Native ELF (DECISION) — evidence for: loading takes no internal heap (memory-series: before==relocated, 581 samples); PSRAM returns to the
  same level after repeated launches (memory-series §"ELF input buffer"); import-free validator; callbacks µs-scale. Against: no isolation
  (V15), any fault = reboot + block by digest, Xtensa-only binaries, ld workaround for libgcc (Rep4App.cmake). Assessment: justified for
  trusted apps; the 16 KiB image limits, not the format, are the binding constraint.
Single Application Executor (DECISION) — for: teardown between callbacks means no ELF frame at unload (the basis of safety); no app
  locking; measured idle latency ~70 µs. Against: any synchronous service wait stalls the app and teardown (ui transitions); batch yield
  costs 14.8 ms (F5, open). Assessment: keep.

## 3. Deletable leftovers (evidence = grep over main, components, platform, tests, tools, sdk)
| Item | Evidence of no production use |
|---|---|
| main/app_runtime.c adopt_abi3_data() + static storage_buffer[512] | only copies the ABI 3 blob; no compat required. Called once (:220) |
| roundie_packages_data_write() (packages/manager.c:674) | only tests/test_packages.c calls it: nothing writes the blob any more |
| roundie_packages_data_read(), RPD1 format, "data" file, RP1 DATAHASH (main/package_diagnostics.c data_hash_command), tools/hardware_validation/run_p1_datahash.py, ROUNDIE_PACKAGES_DATA_CAPACITY | readers are only adopt_abi3 and DATAHASH; the P1 script checks a blob that ABI 4 apps never write, so its pass/fail is meaningless now |
| roundie_elf_status_t users_delivered, ui_delivered, last_value, timer_handle, subscriptions, events_dropped, events_rejected | header comment roundie_elf.h:63; never assigned non-zero; only printed (elf_diagnostics.c:701-717, desktop.c:1192-1198) and validated (roundie_elf.py) |
| roundie_elf_budget_t queue_peak, dropped, coalesced, rejected, discarded | never written in manager.c |
| ROUNDIE_ELF_EVENT_CAPACITY (roundie_elf.h:18) | only a comment in tools/roundie_budget.py:18 |
| validate.c / validate_x86_64.c `else` branch (12-byte ABI metadata), roundie_elf_abi table | unreachable: roundie_elf_abi() returns non-NULL only for 4, so `abi == REP4_ABI` always after the CHECK (validate.c abi_table) |
| tools/roundie_native_app.py --entry choices rep_app_entry, _v2, _v3 (:63, usage :9) | loader accepts rep_app_entry_v4 only |
| roundie_app_ui bridge version-1 LABEL path; VIEW/BUTTON are the only v1 users | ui4_state.c builds v1 only for view and BUTTON, LABEL is v2; v1 LABEL reachable only from tests. Better: one request version |
| REP3_* names, rep_ui_*_v2_t names (roundie_ui_widgets.h) | internal only; rename, not dead |
| rep4_core_check_manifest, rep4_core_op_count, rep4_events_pending, log_ring_init, roundie_elf_crash_fresh, roundie_elf_sub_post_handle (non-deferred), rep4_handles_revoke | callers only in tests (or none); check_manifest is a wrapper of rep4_check_services |
| docs/app-abi.md (and ABI 1–3 sections of device-services, app-ui.md/app-lifecycle.md ABI text) | describe removed code |
| `resources_acquired = 2` / `resources_released += 2` (M execute/unload) | constants that cancel; inflate accounting, test nothing |
Intermediate layers worth collapsing: ui4 -> ui4_state -> bridge -> render (keep bridge, drop v1/v2 translation); per-service
  *_state.c + *.c split is testability, keep. main/elf_diagnostics.c also drives production admission under CONFIG_ROUNDIE_DEV_ELF
  (app_runtime.c reconcile -> roundie_elf_poll -> roundie_app_runtime_admit): harmless indirection, move abort_transfer to a hook.
Not verified for deletion: examples/usb_*_probe, main/ diagnostics unrelated to ABI.

## 4. A0.8 — criteria analysis (none changed)
C1 REP4 "diag memory stable across cycles" (run_rep4_diag.py:316-327): max-min of internal_free and psram_free at `before` of 10
  launches, each <=2048.
  Purpose: catch per-instance leaks through load/unload.
  Inadequate (VERIFIED): false FAIL from unrelated state (63/64 with Wi-Fi toggling; same-state spread <=60 B; internal-heap-audit §9);
  false PASS for leaks <=~227 B/cycle; ignores `after`, largest block, exec; cycle 0 includes one-time allocations; only the diag app
  (ui, draw, audio, motion, power, display steps do no memory comparison); noise from other tasks.
  Proposed: (a) per-owner zero check after quiescence (storage4_pending==0, detached==0, UI retired, no audio stream): export
  outstanding frames, resource bytes, job slots, holds, widgets, core blocks, handles — all must be 0, per service step; (b) heap task
  tracking for executor/io_worker allocations; (c) keep global heap as trend: discard warm-up cycle, N>=20, slope/leak_check, per device
  state, state recorded (radio, face). Effect: detects smaller and non-diag leaks deterministically; stops false fails; keeps (c) as net.
C2 Global free heap as unload-correctness indicator (status before/after, run_m8 :662-676, endurance LEAK_TOLERANCE).
  Purpose: cheap end-to-end leak detector. Inadequate: global (LVGL, face, Wi-Fi, services, logging all move it); unload is asynchronous
  w.r.t. DETACHED jobs (`after` is sampled inside unload() while job data may live — VERIFIED M unload vs storage4 worker); PSRAM and
  internal are only two numbers. On desktop loader_memory returns zeros (E/linux/loader.c:55-60) and reserve is always true, so no desktop
  run measures memory. tests/test_elf.c:352 mocks free = 1000000 - live heap_caps bytes: before==after there checks heap_caps only, not
  malloc (storage job data) — but the test also counts live allocations.
  Proposed: C1(a) as the correctness gate; global heap informative + trend. Effect: stronger attribution; keeps unknown-leak coverage.
C3 One-time allocations. Evidence: Wi-Fi first use retains 8 589 B in 31 allocations (heap trace, memory-series N1 retest); ~0.3 K after
  first start; lazy lwIP/event loop/PHY locks. REP4's compare-at-launch and leak_check(warmup) only partly allow for this.
  Proposed: explicit warm-up per subsystem (run each service once), snapshot, then measure; assert the one-time cost against its own
  budget (table per subsystem). Effect: a growing one-time cost stays visible instead of being discarded as warm-up.
C4 DETACHED resources. Accounting at unload ignores them (they are not handles); run_rep4_diag saving() waits detached==0 (:285-291) but
  memory comparison does not wait for storage pending. Proposed: sample memory/counters only when detached==0 and storage pending==0;
  add a case: unload with 4 detached writes, next instance launched immediately, assert slots recover and data lands; same for audio
  stop->reopen. Effect: covers cross-instance interference now only host-tested.
C5 Memory of services independent of apps (audio capture, Wi-Fi, draw frames are per instance; LVGL pool, UI widgets, face store,
  storage caches are system). No criterion budgets them separately; boot_min mixes all. Proposed: per-scenario table of
  (service off / on / off again) deltas with its own return-to-level assertion (audio-on-demand did this by hand: +-268 B). Effect: a
  service that does not release is caught even if the global gate has margin.
C6 boot_min >= 65536 (DECISION, internal-heap-audit §9.2).
  Purpose: reserve against exhaustion, lifetime worst case.
  Inadequate: heap_caps_get_minimum_free_size sums each region's own minimum (not simultaneous); the 32 KiB DMA reserve region is added
  after start-up with min 0, so ~32 KB low by construction (~33.2 K gap, ~1.2 K real) — docs §9 source analysis, "not yet shown on a
  board" (PENDING). Order-dependent, one value per boot, cannot be attributed to a scenario; window monitor resets it on spike images.
  Proposed: gate on phase_min (local minimum window) per scenario AND largest block, report boot_min. Thresholds must be re-derived:
  switching metric at the same 65536 would loosen the gate by ~32 K — e.g. gate = 65536 + measured accounting offset, verified on board
  with heap_caps_print_heap_info first. Effect: per-scenario regression detection, comparable across images; without recalibration, weaker.
C7 largest_free_block (self-test floor 16 KiB free / 8 KiB largest, main.c ~2305; leak_check 4096; run_m8 4096).
  Purpose: fragmentation. Inadequate: one tiny one-time lock placed high cut it 126 976 -> 81 920 permanently (N1; cause INFERENCE in
  docs) = would read as leak/regression though no capability was lost; 8 KiB floor is below real needs; loader reserve checks free, not
  largest. Proposed: assert largest >= biggest contiguous internal/DMA request of the next workload (task stacks, DMA strips, TLS),
  measured after warm-up; trend only for leak detection. Effect: fewer false alarms, catches fragmentation that actually breaks a feature.
C8 GUI frame time: mean BENCH frame period <=1.10x baseline (internal-heap-audit §8; step 3 FAIL 1.137).
  Purpose: no GUI slowdown from moving code/data to PSRAM.
  Inadequate: period = time between ends of GUI loop iterations of full frames (gui_diagnostics.c:80-108), not scanout; includes loop
  sleep; step-3 means 70 382 -> 80 001 us and 71 299 -> 80 580 us; 80 000 = 8 ticks at 100 Hz, so tick quantisation can turn a small
  delay into +14 % (HYPOTHESIS; check handler_us_mean and period histogram); "one run per point" (memory-series step 3), no variance;
  excludes OTA. Proposed: gate on handler+flush completion time per frame (µs, p50/p95) plus separate period check, >=3 boots per image,
  state the noise band. Effect: detects <10 ms slowdowns that quantisation hides and avoids tick-edge false fails.
C9 Lifecycle/accounting acquired==released+reclaimed, alloc==0 (run_rep4_diag reclaim/early). Purpose: all resources returned. Gap:
  counts only core-registered things (P1-5) and includes the +2/+2 constants; `outstanding` is derived by subtraction. Keep, add C1(a).
C10 endurance "integrity" (P1-3). Replace dropped/rejected by counters that exist (coalesced for state floods, REP_ERR_LIMIT/BUSY returns,
  unload_blocked, ack_wait_max). Effect: restores a check that is currently vacuous.

## 5. Regression vs integration
- tools/ci/run_tests.py "host" mixes pure unit tests with tests needing Xtensa GCC, IDF sources and build-rep artefacts (CI job `host`
  needs the firmware job and downloads builds, ci.yml:161-192). Locally, the central runtime test (tests/test_elf.py: manager lifecycle,
  teardown, T_ack, detached) cannot run without the cross toolchain because its fixture ELF is Xtensa (INFERENCE from failing cmake step).
  Proposal: commit or host-generate a fixture ELF for test_elf/packages; split groups: unit (no toolchain) / artifact / board.
- check-coverage fails without IDF (test_storage_layout imports gen_esp32part) — VERIFIED.
- Board procedure REP4 is acceptance+regression in one: 64 checks, one aggregate; an environmental fail (Wi-Fi) reads as regression.
- Board-only, no automated regression: suspend/resume has no production trigger (DECISION D4), UNLOAD_BLOCKED only via RE1 HOLD, T9 (no
  foreign access) and T11 SPECIFIED/PENDING, OOM sweep missing (architecture-conformance §"Memory"), 1.75C blocked.

## 6. Host test run (copy /tmp/roundie-audit; gcc 13.3 shim -std=c23->c2x, gnu23->gnu2x; python 3.13)
Extra, only in the copy//tmp: pyserial (pip --target /tmp/rpy), LVGL v9.5.0 git clone into managed_components. Reports /tmp/rreports2.
`tools/ci/run_tests.py host`: 349 run — 330 PASS, 1 FAIL, 13 ERROR, 5 SKIP. (First run without pyserial/LVGL: 325/4/15/5.)
FAIL: test_abi4_layout matrix — i386 only (missing 32-bit libc headers); x86-64, aarch64, armv7e-m, rv32 and header matrix ok;
  xtensa/riscv gcc SKIPPED inside.
ERROR (environment): no xtensa-esp32s3-elf-gcc (coin_elf cmake verified; same cmake step for the others): test_abi4_loader, test_app_ui,
  test_elf, test_packages x3, test_rep4_new; no IDF sources: test_lcd_clock; no build-rep/: test_rep_deployment x5.
SKIP: test_desktop contract x4 (no sdkconfig/IDF_PATH), test_roundie_clock reset reasons (IDF_PATH).
PASS includes test_rep4_units (core/handles/events/leases etc.), watchface, serial hub, CI gate.
Not run: native, desktop-*, lab, graphics, tsan groups (no meson/SDL3/Xtensa); no board. `--check-coverage`: 394 tests, 2 problems
(test_storage_layout import, needs IDF).
Consequence: no failure points at product code, but the lifecycle/teardown evidence in this audit is from reading code, not from running it.
