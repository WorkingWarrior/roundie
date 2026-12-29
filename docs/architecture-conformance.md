# Roundie — architectural conformance review (before `rep_draw`)

**Date:** 2026-12-10. **Code:** branch `eabi`, HEAD `1582a03` (firmware
0.3.164-eabi). **Status:** review and recommendations only. Nothing here is
implemented, ABI 4 stays unfrozen, and `docs/roadmap.md` is unchanged: §18
proposes the roadmap update for discussion.

## 0. Scope, method, labels

The question: does Roundie combine Symbian's resource efficiency with the
organisation of Android's application platform, or is it turning into an
over-built embedded framework?

Method:

- **Six independent reviewers**, read-only: Symbian conformance, Android
  conformance, system architecture, performance/memory/energy, public ABI and
  SDK, graphics before `rep_draw`. None built, flashed or traced anything.
- **Own verification.** Every finding kept here was checked again in code or
  source documentation (file:line below). Reviewer claims that did not survive
  were dropped. Claims that could not be checked are marked **unverifiable**.
- **Corrections to my own brief.** I told the reviewers the CPU runs at 240 MHz
  and the GUI task at priority 1. Two reviewers corrected this:
  - **Fact:** `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ=160` (`build-eabi/sdkconfig:2013`).
    This is a measured choice (docs/display-o2-240-candidate.md: 240 MHz cut
    residual frame time by only 11 %, because instruction fetch dominates).
  - **Fact:** `GUI_PRIORITY 3` (`main/main.c:95`, applied at `main.c:1635`).
- **No new hardware measurements were needed** to answer the question. The
  measurements cited are the recorded ones: E0, M8-B, 3E, E5a and the
  per-service "Measured" paragraphs. Pending experiments are listed in §19.

Each finding carries one of these categories:

| Category | Meaning |
|---|---|
| **CONFORMANT** | Matches the documented intent |
| **COMPROMISE** | Justified embedded compromise: deviates from Symbian/Android for a stated hardware or scope reason |
| **CORRECT** | Deviation that needs correction |
| **COMPLEX** | Unnecessary complexity |
| **UNVERIFIABLE** | Cannot be decided from code or recorded measurements |

**Technical debt** is listed separately (§11). It is internal, works today,
and does not change the contract.

Sources are labelled throughout: **fact** (code, document or measurement),
**decision** (recorded), **interpretation** (mine or a reviewer's),
**pending** (an experiment with a criterion).

## 1. Answer

**Mostly yes, with one systemic gap and one systemic risk.**

**Where it matches.** On the application path Roundie is a faithful,
MCU-sized Active Scheduler:

- one executor, run-to-completion callbacks, wake-on-post;
- asynchronous operations whose terminal record is reserved at submit;
- generation-checked handles reclaimed at stop;
- coalesced state events.

That path is lean, and E5a measured it:

- motion sample → application callback: 128–134 µs mean;
- empty-callback dispatcher: `latency_max` 100–107 µs.

The application-platform organisation is recognisably Android's:

- manifest REQUIRE/USE;
- install sessions with atomic activation;
- install-time permissions;
- capped wake-lock-style leases;
- one foreground app with a defined lifecycle.

The core is one shared mechanism, not a framework per service:

- six ABI 4 services total 2,384 lines of glue and pure policy
  (`components/roundie_elf/*4*.c`);
- they share one handle table, one dispatcher, one operation table and one
  subscription table (`rep4_core.c`, `rep4_events.c`, `rep4_handles.c`).

**Gap: the system side does not follow "work only when needed".** The GUI
loop, `system_worker`, `io_worker` and the executor wake on fixed 1-tick
(10 ms) timeouts even when idle, and they poll shared mailboxes instead of
being signalled (§13). This is an implementation pattern, not a hardware
limit or an architectural decision, and it is the main thing standing between
Roundie and Symbian-class idle efficiency (automatic light sleep).

**Risk: the contract is being specified ahead of use.** The ABI 4 foundation
already contains:

- event kinds that nothing produces (`REVOKED`, `EXPIRED`, `SERVICE_STATE`,
  `AVAILABLE`);
- a stream FIFO with no producer;
- holds with no production holder;
- a suspend contract with no production trigger.

None of these is expensive today. But freezing them freezes untested
semantics, and that is how an embedded platform drifts into a framework.
§16 lists what to settle before the freeze.

The verdict is not "over-built framework". It is a lean core with a polling
system shell and a slightly over-specified contract. Both are correctable
without changing the architecture.

## 2. The original vision, reconstructed

### 2.1 Documented

- **Philosophy** (docs/specification.md §1.2, REP v0.4, 2026-10-17, the same
  day as the first commit `7846a45`): "ESP32-S3 is a microcontroller, not an
  application processor"; REP "is not to implement a miniature Linux,
  Android or Symbian"; selected platform functions "without unnecessary
  overhead".
- **Priorities, in order:** reliability and recoverability, memory and
  resource management, GUI responsiveness, predictable timing, simplicity,
  ABI stability, modularity, extensibility.
- **Inspirations** (§1.3):
  - Symbian: Active Objects, Active Scheduler, ECom, Descriptors.
  - Android: Application Lifecycle, PackageInstaller, Wake Locks.
  - Wear OS: round UI.
  - No code or system dependencies are carried over from either.
- **Exclusions** (§1.4): WASM, interpreters, VMs, full POSIX, processes, full
  IPC, several ELFs at once, a custom bootloader, a Linux-like linker.
- **Logical components** are not tasks or singletons (§4.1: "Nie wymaga on
  osobnego taska, globalnego singletonu ani frameworka").
- **Runtime** "inspired by Symbian Active Objects" (§5.1): no application main
  loop, callbacks on events, one application, one executor.
- **Principles** (§26): Native First, Event Driven, Explicit Ownership, Stable
  ABI, Controlled Imports, Round First, Recovery First, Asynchronous by
  Design, Measure Before Optimize, **Simple Before Generic**, Hardware
  Reality, Testable Architecture.
- **ABI 4 service model** (docs/device-services.md §0.2, §1, §18; user
  decisions of 2026-12-08): zero-import ELFs and run-time `service_get`.

### 2.2 Interpretation

The user's phrasing, "Android's application-platform ergonomics and
organisation with Symbian's resource efficiency", is not literally in the
documents. It is a fair summary of §1.2–1.3:

- the Android column lists *organisation* features (lifecycle, packages,
  power policy);
- the Symbian column lists *execution and memory* features (active objects,
  descriptors).

"Efficiency" in the Symbian sense means more than fast code. It means
**nothing runs unless an event requires it**, every request completes
exactly once, and memory ownership is explicit. This review judges Roundie
against that reading.

### 2.3 Drift since v0.4

These changes are documented and were decided, so they are not drift:

- ABI 1–3 import-based access was replaced by zero-import run-time
  `service_get` for ABI 4 (device-services §18 decision 1).
- A fatal application fault resets the device and blocks the application
  instead of entering Safe Mode (§8.5 decision, F7).
- XIP from PSRAM at 160 MHz with `-O2` (measured; spec §11.3).

Undecided drift, also listed in §8:

- The ABI 4 event vocabulary diverged from the spec's state machines
  (§8 item D3).
- `draw` was specified on top of an ABI 4 `ui` service that does not exist
  (D5).

## 3. Current architecture (fact)

### 3.1 Layers and placement

| Spec layer | Where it lives | Observation |
|---|---|---|
| Applications | `examples/*` (diagnostic and demo ELFs) | No non-diagnostic ABI 4 app exists yet |
| SDK | `include/rep/rep4*.h` (1,459 lines incl. ABI 1–3 headers), `sdk/` (CMake module, linker script, `rep4_runtime.c` with `mem*` only) | Headers are clean: only `<stddef.h>`/`<stdint.h>` (`rep4.h:18-19`) |
| Application Runtime | `components/roundie_elf` (10.3 k lines; `manager.c` 2,389) and `components/roundie_app_ui` (ABI 3 UI bridge) | Pure core (`rep4_*.c`) plus glue per service |
| System Core | `roundie_audio`, `roundie_power` (pure policy), `roundie_storage*`, `roundie_packages`, `roundie_launcher`, `roundie_watchface`, `roundie_ota`, `roundie_boot_guard`, `roundie_time`; **and** much of `main/` | System workers live in `main/` (§11) |
| HAL | `components/roundie_board` (5.5 k lines, two boards) | Public header exposes no IDF driver or LVGL types |
| Port | `platform/linux` (6.6 k lines) | Compiles the real runtime and services (`meson.build`); replaces only sinks and seams |

**Fact:** dependency direction holds. `roundie_elf` does not depend on
`roundie_board`; hardware reaches the services through config structs pushed
from `main` (`main.c:1450-1477`). The component graph has no cycles
(reviewer 3, from CMake REQUIRES/PRIV_REQUIRES).

### 3.2 Tasks (fact)

| Task | Priority | Core | How it waits | Source |
|---|---|---|---|---|
| GUI (`app_main` loop) | 3 | 0 | `vTaskDelay(min(lv_timer hint, 10 ms))`, at least 1 tick | `main.c:94-95, 1653-1763` |
| `rep_executor` | 2 | 1 | semaphore with a 1-tick timeout (idle); esp_timer for deadlines under 10 ms | `executor.c:117-127, 186`; `manager.c:1919-1920` |
| `system_worker` | 4 | any | non-blocking serial read plus `vTaskDelay(10 ms)` | `main.c:555, 577-581, 1415` |
| `io_worker` | — | any | `xQueueReceive(…, 10 ms)` | `io_worker.c:181-182` |
| `motion` sampler | 4 | 1 | notification, no timeout when unused; timed at the subscription period | `main.c:220-263, 277` |
| `audio` (speaker) | 4 | any | queue, 1 tick while a stream is open | `audio.c:387, 453` |
| `audio_in` (capture) | 4 (1 while the codec opens) | any | notification, no timeout when idle; blocking I²S read | `capture.c:126, 212` |

**Fact** (`build-eabi/sdkconfig`):

- `CONFIG_FREERTOS_HZ=100`;
- `CONFIG_PM_ENABLE` not set, so there is no DFS and no automatic light
  sleep;
- XIP from PSRAM;
- PSRAM at 80 MHz;
- LVGL 9.5, 64 KiB pool, 2 × 14,400 B internal DMA strips.

## 4. Symbian comparison

Symbian facts are general knowledge (Symbian OS Internals, Symbian OS
Explained, EKA2), not fetched sources.

| Mechanism | Symbian OS 6–9 | Roundie | Category |
|---|---|---|---|
| Active Objects and Active Scheduler | One scheduler per thread. RunL runs to completion. A leave goes to RunError | One executor loop (`executor.c:151-230`), one event per callback (`manager.c:1935`). A non-zero result stops and unloads (`manager.c:1943-1947`). Batches are budgeted, with a yield | **CONFORMANT**. No per-AO priority: one app with one global sequence makes it unnecessary (device-services §9.3) |
| Callback overrun | Not bounded within the thread | Budget is soft: logged and counted (`manager.c:1540-1546`). A hang trips the task watchdog and resets (§8.5) | **COMPROMISE**. The 2 s executor deadline is already PENDING (§8.5) |
| Asynchronous requests (`TRequestStatus`) | Completion signal plus code. Cancel must be honoured. Stray-signal panic | Operation handle; **terminal record reserved at submit** (`rep4_core.h:31-38`); one `COMPLETED` per operation; `DETACHED` at stop | **CONFORMANT**, and stronger: completion cannot be lost to a full queue |
| Client–server (`RSessionBase`/`CServer2`) | Kernel IPC, message copy, server threads | Function tables in one address space; `instance` checked per call (`manager.c:951`); borrowed pointers range-checked (`manager.c:812-834`) | **COMPROMISE**. No MMU means no IPC; spec §7.1 says this is not a sandbox |
| Version negotiation (ECom, `TVersion`) | Interface UID plus version at connect | `service_get(id, major, min_minor)`, `REP_HAS` by table size (`rep4.h:217-227`) | **CONFORMANT** |
| Dynamic code (polymorphic DLL, ordinals) | One exported factory; shared DLLs | Zero-import ELF, one entry `rep_app_entry_v4`; statically linked helpers | **CONFORMANT**, and better for one app at a time. Costs flash per app |
| Handles (`RHandleBase`) | Per-process handle index; the kernel reclaims at process death | Type + slot + 20-bit generation (`rep4_handles.h:15-17`); tombstones give an exact `STALE`; owner reclaim at stop | **CONFORMANT**, and stronger on stale detection |
| Memory (per-thread heap, descriptors, OOM testing) | `RHeap` per thread; descriptors carry length and max length; `__UHEAP_FAILNEXT`, `__UHEAP_MARKEND` | Per-instance quota and owner-tagged blocks freed at unload (`manager.c:951-1010`); explicit lengths in ABI structs; fixed record pools in the core | **CONFORMANT**. **Missing:** a systematic fail-Nth-allocation sweep. `tests/test_elf.c:297` has a single `fail_alloc` flag. Storage text has no length (§8, D6) |
| Timers (`RTimer`, `CPeriodic`) | Missed ticks are skipped, not queued | `expirations` count when coalesced (`rep4.h`); one-shot plus periodic | **CONFORMANT** |
| Hardware arbitration (DevSound/MMF policy) | Priority plus preference; preemption and "resource lost" | Audio arbiter: one owner per direction, same-rate duplex, system sound preempts `audio_out` (`audio.c:403-436`); full priority ladder specified but not built | **CONFORMANT in design**. Building the ladder before a second client exists would be **COMPLEX** |
| Power (EKA2 domain manager) | Ordered domain transitions; apps had no sleep inhibit | Leases with grant, cap and user precedence (`power4_lease.c:90-102`); `SLEEP_INHIBIT` withheld | **CONFORMANT**. Closer to capped Android wake locks; see §5 |
| Crash handling | Thread panic; the kernel kills and cleans up; the system survives | Any application fault resets the device; the image is blocked; Safe Mode after the third fault in a row (§8.5, F7) | **COMPROMISE**. On a flat address space a wild store can corrupt the firmware, so restart-and-block is correct |
| Idle discipline | Every server blocks in one wait-for-any-request; nothing runs without a request | Application side: wake-on-post, sampler and capture block without a timeout. **System side polls at 100 Hz** (§13) | **CORRECT** (system side) |
| System overhead | A server thread per concern, IPC per request | No thread per service; one GUI task, one executor, workers per latency class | **CONFORMANT**: lighter than Symbian |

Symbian ideas **worth adopting**:

- an allocation-failure sweep in host tests;
- turning `outstanding > 0 after an orderly stop` into a test failure (the
  `__UHEAP_MARKEND` idea; the counters exist in `manager.c`);
- blocking every system task on one wait-for-any source.

Ideas **not to adopt**:

- per-AO priorities;
- client–server IPC and server threads;
- cleanup stack and leave/trap (setjmp would break run-to-completion);
- shared DLLs;
- kernel-enforced capabilities (impossible without an MMU);
- in-place recovery after a fault.

## 5. Android comparison

Android facts are general knowledge (AOSP and developer documentation across
1.x–modern), not fetched sources.

| Mechanism | Android | Roundie | Category |
|---|---|---|---|
| Lifecycle | Activity callbacks; background processes may be killed; `onSaveInstanceState` | Descriptor init/start/on_event/suspend/resume/stop/destroy (`rep4.h:274-284`), teardown order §8.4; one foreground app; persistence through storage and detached writes | **CONFORMANT** (simplified) |
| Suspend trigger | Something else takes the foreground | **Fact:** "SUSPEND has no production trigger today" (device-services §8.3). Only diagnostics suspend; the launcher unloads | **CORRECT** before freeze (D4) |
| Packages | APK, `versionCode` ordering, signatures | RPK1/RPK2 envelope + manifest + one ELF, SHA-256; strictly higher version (package-manager.md:89); unsigned dev profile | **COMPROMISE** (signatures are pending, roadmap: before 1.0) |
| PackageInstaller sessions | open/write/commit/abandon; staged installs | BEGIN/DATA/END/INSTALL(sha256)/ABORT, timeouts, inactive slot plus atomic rename (package-manager.md:52-69) | **CONFORMANT** |
| System services (`getSystemService`, Binder) | Named services, AIDL | Permanent numeric IDs, versioned tables, `service_info` (`rep4.h:50-113`) | **CONFORMANT**, and lighter |
| Feature discovery (`<uses-feature>`, `hasSystemFeature`) | required true/false | `REP4_REQUIRE`/`REP4_USE`, feature bits, `describe()`; an unmet REQUIRE refuses launch (`rep4_core.c:166-179`) | **CONFORMANT** |
| Permissions | Install-time (≤ 5.x), runtime (≥ 6.0), revocation | Three manifest bits (`rep4.h:81-84`); granted by declaration (`rep4_core.c:234-235`); five permission states reported | **COMPROMISE** for the MVP. Consent UI, switches and indicator are PENDING (§12.8) |
| Handler, Looper, MessageQueue | Unbounded queue, no classes | Bounded, classed dispatcher: lifecycle, terminal, completion, state (coalesced), stream (drop oldest, counted) (§9.2) | **CONFORMANT**, and an improvement |
| Wake locks | Partial/full; leaks; later Doze and JobScheduler | Leases with 2 min grant, 10 min cap since user input; the user always wins; expiry is an ordinary completion | **CONFORMANT** with where Android ended up. `SLEEP_INHIBIT` not offered (§0.2 req. 3) until automatic sleep exists |
| Audio sessions (AudioFocus, AudioFlinger) | Advisory focus; mixing and resampling | One owner per direction; same-rate duplex; `BUSY` at another rate | **COMPROMISE**: one clock domain, no mixer. `BUSY` covers "held" and "other rate"; `describe()` exposes rates |
| Input | `InputDispatcher`, `ACTION_CANCEL` | Specified (§12.4, gesture records with a guaranteed `CANCEL`); **not implemented in ABI 4** | **UNVERIFIABLE** (no implementation) |
| Rendering | View tree, RenderThread, Surface, SurfaceFlinger | ABI 3 retained widgets through a copied FIFO; ABI 4 has no `ui`/`draw` (§14) | See §14 |
| HAL separation | Treble/HAL | `rep4.h:14-15`: "nothing here depends on ESP-IDF, FreeRTOS, LVGL, the processor or the board"; logical units (§6) | **CONFORMANT** |
| SDK ergonomics | `Context`; optional lifecycle overrides; listeners in a few lines | All 7 callbacks mandatory (`manager.c:2225-2235`); `instance` passed to every call; `const void **` plus cast at `service_get`; `struct_size` set by hand; no libc in the SDK (`-nostdlib`, `sdk/cmake/Rep4App.cmake`) | Mixed: correct and explicit, verbose. See §8 D7 and §17 |

Android ideas **worth adopting**:

- a bound context object, as an SDK inline helper, not ABI;
- optional lifecycle callbacks;
- the launcher reading name, icon and permissions from the manifest without
  loading the ELF (check the registry before adding anything).

Ideas **not to adopt**:

- Binder, AIDL, processes;
- Intents, content providers, broadcast receivers, back stack;
- AudioFlinger mixing and advisory focus;
- per-request runtime permission prompts;
- Doze, JobScheduler, WorkManager;
- `onSaveInstanceState`.

## 6. Component conformance matrix

| Component | Role conformance | Efficiency | Main finding | Category |
|---|---|---|---|---|
| Board HAL (`roundie_board`) | Clean public header, capability macros | Touch read only on IRQ (`board.c:525-529`) | — | CONFORMANT |
| ABI 4 core (`rep4_core/events/handles/struct`) | Pure, host-tested | Fixed pools, no allocation on post | Stream FIFO and four event kinds unused (D3, X1) | CONFORMANT / COMPLEX (unused parts) |
| Loader and validator | Zero-import check, range checks | ELF into PSRAM | RISC-V relocations and the 3-byte callback check are Xtensa-only (§15) | CONFORMANT (current target) |
| Manager (`manager.c`) | Lifecycle, registry, budgets, ABI 1–4 | — | Four ways of wiring service hooks (D1); 2,389 lines with ABI 1–3 inline (T1) | CORRECT / debt |
| Executor | Active Scheduler | Wakes every tick when idle, even unloaded (P4); TWDT add/delete with `calloc` per step (P6) | — | CONFORMANT design, CORRECT implementation |
| ABI 4 public SDK | Versioned, portable layout (8 targets) | — | Event model, manifest major, optional callbacks, ID width, constants (D3, D2, D7, D8, D9) | CORRECT before freeze |
| Service registry and negotiation | `service_info`, `service_get` | — | One major per declaration (D2) | CORRECT |
| Event dispatcher | Classes, coalescing, reserved terminals | 64 B record, measured sub-0.2 ms | — | CONFORMANT |
| Lifecycle | §8.4 order verified in code (`manager.c:1607-1630`) | — | Suspend has no trigger (D4); motion releases lazily (D1) | CONFORMANT / CORRECT |
| Handles and resources | Generations, tombstones, owner reclaim | — | `REP4_SUB_SLOTS 8`, global (`rep4_core.h:100`), will bind first (S1) | CONFORMANT |
| RPK2 and manifests | Install-time checks, INCOMPATIBLE state | — | Manager pre-transfer check pending (F6) | CONFORMANT |
| BootGuard and Safe Mode | Recovery First | — | — | CONFORMANT |
| storage and DETACHED | Detached writes on system buffers | Quota scan per write, 9.3 ms per file (F8) | `io_worker` not woken by submit (P3); names without length (D6) | CONFORMANT / CORRECT |
| power | Leases | GUI and worker poll the mailbox (P1, P2) | — | CONFORMANT / CORRECT (energy) |
| display | describe/state/subscribe | — | — | CONFORMANT |
| motion | Sampler blocks when unused | I²C polling at the period (INT unverified) | Lazy release after stop (D1; fixed for stop and suspend 2026-12-17, board validation pending) | COMPROMISE |
| audio_out / audio_in | Sessions, arbiter, duplex | Measured write 42 µs, read 34 µs | Session code duplicated (T2); `audio_out.open` has no `flags` (D10) | CONFORMANT / debt |
| GUI and LVGL | GUI task owns LVGL; no app callbacks from LVGL (`render.c`) | 100 Hz loop, also with the screen on and idle (P1) | — | CONFORMANT / CORRECT |
| Desktop (`platform/linux`) | Runs the real runtime | — | Composition root duplicated (T4); spinlock vs. mutex hides long sections | CONFORMANT / COMPROMISE |
| Diagnostics | Optional trace build with zero production cost (E5a) | — | About 12 diagnostic and bench files compiled into firmware (`main/`) | COMPROMISE (dev profile); debt (placement) |

## 7. Good architectural decisions (keep)

1. **One pure ABI 4 core shared by every service.** Services are glue and
   pure policy of 65–520 lines each. There is no per-service framework
   (`components/roundie_elf/*4*.c`, 3,743 lines including the core).
2. **Terminal records reserved at submit, `DETACHED` operations, wake after
   unlock.** No lost completion, no late completion into freed memory, and no
   FreeRTOS calls in critical sections. The last was fixed in E5a `6480dd0`
   and is asserted by host mocks.
3. **Generation handles with tombstones** and an exact `STALE`.
4. **Zero-import ELF with run-time `service_get`.** This removes symbol
   allowlists from the compatibility story and fits one app at a time.
5. **The public ABI is free of the platform.** Fixed-width data structs with
   layout checked on 8 targets, including `rv32 ilp32/ilp32f`
   (`tests/abi4/check_abi4_layout.py`); 32-bit scalar and pointer arguments
   only; no LVGL, FreeRTOS or IDF types.
6. **LVGL never calls application code.** Widget events become system
   callbacks with an index (`components/roundie_app_ui/render.c`), so
   unloading an ELF cannot leave a dangling LVGL callback.
7. **The desktop compiles the real runtime and services.** It replaces sinks,
   not logic (`meson.build`, `platform/linux/audio.c:1-13`).
8. **Measured configuration choices:**
   - 160 MHz + XIP + `-O2` (display-o2-240-candidate.md);
   - esp_timer only for deadlines under 10 ms, after a per-wait timer was
     measured at +30 µs per motion event (E5a §6);
   - no Flash mmap, so Flash writes do not stall cache or PSRAM
     (docs/baseline/e0-1.85b.md:322, 361: `mmap_remain=0`).
9. **Fault policy: restart and block the application.** This is the honest
   response without an MMU.
10. **Leases with caps and user precedence**, the post-Doze lesson, applied
    from the start.

## 8. Confirmed deviations that need correction (CORRECT)

Each item below was verified in code by me.

**D1. Service hooks are wired four different ways.**
- Generic `rep4_core_stop` (`manager.c:1611`).
- Hard-coded `power4_end`/`audio4_end`/`audio_in4_end` at stop
  (`manager.c:1614-1616`), repeated with `motion4_pause` at suspend
  (`manager.c:1998-2001`).
- A static release-hook table with a test-only public register function
  (`manager.c:779-799`, `roundie_elf.h:129`).
- Lazy release in motion: the sampler drops the sensor only at its next
  period (`motion4.c:45-53`).

Every new service edits `manager.c` in two or three places, and the
per-service order is implicit. **Fix:** a per-service ops struct passed to
`roundie_elf_service_add` (`on_stop`, `on_suspend`, `on_resume`, `released`),
iterated in one documented order.

**Status (2026-12-17): IMPLEMENTED, host-tested; board validation PENDING.**
`roundie_elf_service_ops_t` (`manager_private.h`) is passed to
`roundie_elf_service_add`; the manager calls `on_stop`, `on_suspend` and
`on_resume` of every service in the order the services were added, and
`released` by service. The hard-coded calls, the static release table and
`roundie_elf_op_register` (X4) are gone. Motion tells its sampler on stop and
suspend, and the sampler's wait ends on that notification
(`main/main.c`), so the sensor stops without waiting out its period. A
subscription the application closes itself is still dropped at the next
period (no close hook; unchanged). Tests: `test_elf` hook order and counts,
motion notifications; mutations: 6/6 killed.

**D2. One major per manifest declaration.** `service_get` refuses any major
other than the declared one (`rep4_core.c:253`). An application therefore
cannot run on firmware offering only `motion` 1 and also on firmware offering
only `motion` 2. This undercuts §3.1/§3.6 (major versions and deprecation).
**Fix before freeze:** a `major_min..major_max` range per declaration.

**D3. The event vocabulary differs from the spec.**
- **Fact:** nothing produces `REP_EVENT_REVOKED`, `EXPIRED`, `SERVICE_STATE`
  or `AVAILABLE` (grep over `components/`, `main/`, `platform/`,
  `examples/`).
- Leases end with `COMPLETED` + `REP_ERR_TIMEOUT` (`rep4_power.h:30-36`).
- Sessions end with `COMPLETED` + an end reason (`rep4_audio_in.h:75`).
- §7.3 and §8.2 still promise `REVOKED(reason)` and `EXPIRED`, and §8.2's
  `REP_OPEN_F_NOTIFY` does not exist.

**Fix before freeze:** either write the rule "terminal = `COMPLETED` +
status + per-service reason" into §7.3/§8.2 and mark the unused kinds
reserved, or produce them. *Recommendation:* the former. It is what the code
does, and it is simpler.

**D4. Suspend is in the contract with no production trigger** (device-services
§8.3; launcher unloads). The descriptor requires the callbacks, and the
semantics for leases, timers, `F_GAP` and dropped streams would freeze
untested. **Decide before freeze:**
- (a) keep suspend, and name the first trigger (system overlay, alarm,
  incoming notification), with one device test; or
- (b) keep the callbacks but document that the system may stop instead of
  suspending.

*Recommendation:* (b) plus optional callbacks (D7). Either way, record a
decision.

**D5. `draw` depends on an ABI 4 `ui` that does not exist.** §12.5
`canvas_attach(ui_canvas_widget, …)`. `REP_SVC_UI`, `DRAW` and `INPUT` are IDs
only, with no headers (`include/rep/`). ABI 4 applications cannot show any
UI today. Roadmap E1/E2 still describe `rep_ui` work in ABI 3 terms. **Decide
before implementing `draw`:** see §14.4.

**D6. Storage names are NUL-terminated with no length** (`rep4_storage.h:53-59`).
This breaks §4.4 ("UTF-8 with an explicit length"). It works, but a future
call gate would have to rescan. Fix within `storage` major 1, before its
freeze.

**D7. All seven descriptor callbacks are mandatory.** `loaded_range` is
checked on each (`manager.c:2225-2235`), so every application writes empty
`suspend`/`resume`/`destroy`. Making NULL legal *later* would let new
applications load on old firmware that calls NULL. **Decide before freeze.**

**D8. Service ID width is inconsistent.** It is `uint32_t` in
`rep_service_info_t`, `rep_table_header_t` and `service_get`, but `uint16_t`
in `rep_event_v4_t` and `rep4_service_decl_t` (`rep4.h:131, 198`). Declare IDs
16-bit in §4.

**D9. Pending policy values are public constants.** Examples:
`REP_POWER_LOW_PERCENT`, hysteresis, `LEASE_GRANT_US`/`CAP_US`
(`rep4_power.h:76-86`, while §11 says "thresholds PENDING"),
`REP_STORAGE_IO_MAX`, and the audio chunk sizes. Under §3.4 these could never
change. Move them into `describe()`/`limits`, or label them informative.

**D10. `audio_out.open` has no `flags`** (`rep4_audio_out.h:102`), while
`audio_in.open` does (`rep4_audio_in.h:106`). Fix before `audio_out` 1.x
freezes.

**D11. Polling system tasks.** See §13 (P1–P4). This is a deviation from the
Symbian half of the philosophy. It is local and changes no ABI.

**D12. Documentation drift.**
- §9.2 says the dispatcher is "not yet wired", against F5 ("wired").
- §16 T3 lists 5 headers; the probe covers 7.
- `docs/app-abi.md` has no ABI 4 chapter.
- PCM "native byte order" (headers) vs. "little-endian" (§4.3).

## 9. Justified embedded compromises (COMPROMISE)

- Function tables in one address space instead of client–server IPC (§4).
- Restart-and-block on any application fault (§4).
- The soft callback budget plus the watchdog. The 2 s executor deadline stays
  pending.
- One owner per audio direction, same-rate duplex, no mixer.
- Cross-core "tick limbo": only core 0 counts ticks (E5a §4). Pinning the
  sampler and using esp_timer for short deadlines are the measured answers.
- Motion polled over I²C at the period. The INT line is unverified; 400 kHz
  and FIFO batching are pending.
- 64 KiB executor stack in PSRAM plus a 64 KiB unmapped guard page
  (`executor_stack.c`), forced by the 64 KiB MMU page and the Xtensa ENTRY
  frame. Measured use is about 3.3 KB.
- Strips in internal SRAM, partial LVGL mode, no TE/vsync (TE on GPIO18 not
  verified, hardware-audit.md).
- A 100 Hz tick with a 33 ms LVGL period gives a 25 fps ceiling (measured).
  Revisit only with the energy measurements.
- Permissions granted by declaration until the consent UI exists.
- `roundie_lock` is a spinlock on target and a mutex on desktop. Host tests
  cannot reveal a long critical section, so the trace build covers it.

## 10. Unnecessary complexity (COMPLEX)

All of these are small; none is a framework.

- **X1. Stream FIFO with no producer.** `rep4_events_post_stream` and its
  8-slot class are used only by `rep4_events.c` and its test. Motion carries
  loss through `sequence`/`gap` in state records. Keep it only if `input`
  (MOVE) is confirmed as its first user; otherwise remove it before freeze.
  **Closed 2026-12-29:** the user chose MOVE as the current position; the FIFO
  is removed (`rep4_events.c`, §9.2 of `device-services.md`).
- **X2. Holds and T_ack with no production holder.** They are used only by
  `RE1 HOLD` (`main/elf_diagnostics.c:266`); F4 already says "remove or
  justify".
  **Closed 2026-12-29:** the user kept holds without extension; `draw` is the
  first production holder (§8.4 of `device-services.md`).
- **X3. Three extension mechanisms per service:** minor, table `struct_size`
  (`REP_HAS`) and 64 feature bits. Feature bits duplicate motion's sensor
  bits (`REP_MOTION_F_ACCEL` vs `REP_MOTION_SENSOR_ACCEL`).
  `REP_SVC_F_DEPRECATED` has no use. This is mild; trim the duplicates.
- **X4. Public test surface:** `roundie_elf_op_register` has no production
  caller (`roundie_elf.h:129`). **Removed** with D1 (2026-12-17).

Considered and **not** complex: the `*4_state.c` files. They are pure,
testable policy, not parallel state machines.

## 11. Technical debt (internal, no contract impact)

- **T1. `manager.c` has four responsibilities in 2,389 lines:**
  - ABI 1–3 tables (`:518-745`);
  - the ABI 4 core API and registry (`:746-1373`);
  - budgets;
  - lifecycle.

  Split it mechanically into legacy, core API and lifecycle files.
- **T2. `audio_out`/`audio_in` session code is duplicated.** The open paths
  (`audio4.c:142-220`, `audio_in4.c:162-235`) differ in 37 of about 150 lines
  after renaming, including the `early_end` race handoff. `media`/`http` would
  copy it a third time. Extract a `rep4_session` helper.
- **T3. `main/` is partly a catch-all.** It holds system workers (motion
  sampler `main.c:205-291`, the storage job worker inside `io_worker`,
  `system_worker` with a serial protocol `main.c:344-700`), LVGL display
  drivers (`main.c:761-1047`), portable code compiled by meson
  (`power_gui.c`, `display_scale.c`) and about 12 diagnostic and bench files.
- **T4. The composition root exists twice:** `main.c:1450-1477` and
  `platform/linux/desktop.c`.
- **T5. Inverted dependency.** `roundie_time` and `roundie_watchface` REQUIRE
  `roundie_elf` only for `roundie_elf_clock_t`.
- **T6. Repeated argument checks.** The aligned-output-handle check repeats in
  8 places across 5 files.
- **T7. Known since E5a and unfixed:** HEALTH reply overflow (1024 B);
  spurious stack-monitor hits (170–310/s, cause unknown).
- **T8. Per-component SRAM attribution is missing.** Internal free heap went
  from 218,439 B (3E.2) to 106,719 B (0.3.130) over mixed configurations. The
  self-test floor is only 16 KiB free / 8 KiB largest (`main.c:1714-1716`).

## 12. Scalability

- **Adding the Nth service** touches about 7 places outside the service: two
  in `manager.c` (D1), `manager_private.h`, two composition roots (T4) and two
  source lists (CMake, meson). With D1 fixed, it drops to four.
- **S1. Limits.** `REP4_SUB_SLOTS 8` is global (`rep4_core.h:100`). An
  application following display, power, motion and audio state already uses
  4, and `input` and `draw` will add more. Handles 32 and operations 32 are
  adequate for one application. These limits are reported through `limits()`,
  so only the fields freeze, not the values (F8). Re-check S1 when `input`
  lands.
- **Services stay cheap at run time:** no task per service, no thread
  boundary, about 6 thin layers and one semaphore give from producer to
  callback (reviewer 3, motion path). That scales.

## 13. Performance as an architectural property

The question here is whether work happens only when needed.

| # | Finding | Evidence | Cost | Cause | Category |
|---|---|---|---|---|---|
| P1 | The GUI loop sleeps at most 10 ms and polls the UI FIFO, the power mailbox and DMA completion. It does this also when idle with the screen on | `main.c:94, 1663, 1685-1688, 1754-1762` | 100 wakes/s on core 0. The power poll alone is 17.4–17.6 µs per iteration (§12.3). UI command pickup is up to 10 ms (estimate) | implementation | CORRECT |
| P2 | `system_worker` polls a non-blocking serial device every 10 ms | `main.c:555, 577-581` | 100 wakes/s (per-pass cost not measured) | implementation | CORRECT |
| P3 | `io_worker` polls every 10 ms; a `storage4` submit does not wake it | `io_worker.c:181-182`; no wake in `storage4.c` | 402 trace events/s (E5a §7); up to 10 ms added per operation | implementation | CORRECT |
| P4 | The executor wakes every tick even with no application loaded | `executor.c:186` → `wait_for` → `wait_ticks(10000)` = 1 tick; `manager.c:1919-1920` | 100 wakes/s on core 1 after the first launch (code reading) | implementation | CORRECT |
| P5 | A saturated batch yields with `vTaskDelay(1)` | `executor.c:168-184`; F5 | 14.8 ms per yield, 37 % of a flood (measured) | IDF tick model + implementation | CORRECT (F5 open) |
| P6 | Every step subscribes to and unsubscribes from the task watchdog; IDF 6.1 `add_entry` calls `calloc` | `executor.c:195-197`; `esp_system/task_wdt/task_wdt.c:179` | 11.2 µs add + 7.0 µs delete per step (measured, E5b) | implementation | fixed in E5b |
| P7 | Copies: event 64 B per event; audio driver→stereo→ring→app | §9; `capture.c`, `audio.c` | read 34 µs / write 42 µs per 2 KiB (measured) | design | CONFORMANT |
| P8 | Long critical sections | E5a §5 | 40 → 24 µs after the fix | fixed | CONFORMANT |
| P9 | Storage quota scan per write, against the §13 claim of RAM caches | F8 | 9.3 ms per file; 330–420 ms round trips (measured) | implementation | CORRECT |
| P10 | `system_worker` (priority 4) above the GUI (3) during gauge restore, up to about 7 s | `main.c:661-667` | GUI gap not measured | implementation | UNVERIFIABLE |

**E5b status (fact, 2026-12-10):** P1–P4 and P6 are fixed; P5 and P9 are
analysed only. Results: performance-tracing.md §9.

**E5b.1 status (fact, 2026-12-15):** the GUI waits for touch and BOOT
interrupts and real deadlines instead of the 33 ms poll; the UI transition
wait is a semaphore; idle heartbeats are 5 s; a fault-injected QMI8658 NACK
starves nothing. Results: performance-tracing.md §10.

**Energy (fact):**
- `CONFIG_PM_ENABLE` is off, so there is no DFS and no automatic light sleep.
- Light sleep is manual (menu or RW1) and refused while an application is
  loaded (V11).
- No current draw has ever been measured (M8-B §9 PENDING).

**Interpretation:** with four tasks on 10 ms timeouts at HZ=100, no idle span
is longer than one tick, so tickless idle or automatic light sleep could not
engage. P1–P4 together are the precondition for any automatic power state.
They are local changes:
- block on a task notification;
- set the timeout to the next real deadline;
- have producers notify.

**Memory architecture vs. Nokia 7650 (interpretation).**

| | Nokia 7650 | ESP32-S3 |
|---|---|---|
| Memory | 4 MB of uniform DRAM | ~512 KB of single-cycle SRAM (the only home for ISR, DMA and timing-critical data) and 8 MB of PSRAM behind 32 KB D- and 16 KB I-cache |
| Code | ROM code XIP from flash at no RAM cost | XIP from PSRAM (measured as dominant: instruction fetch, display-o2-240-candidate.md) |
| Isolation | MMU per process | MMU maps cache pages only (one guard page used) |

On the S3 the binding constraints are SRAM capacity, instruction-fetch misses
and idle discipline, not the 160 MHz clock. Roundie's application side
already has Symbian's idle discipline; its system side does not.

## 14. Graphics: the recommended `rep_draw` architecture (not implemented)

### 14.1 Reference models (general knowledge)

- **Symbian Window Server:**
  - client-side command buffer flushed by IPC;
  - redraw on invalid regions, later redraw stores;
  - backed-up windows (w×h×bpp each);
  - Direct Screen Access with an abort/restart protocol for overlays;
  - NGA surfaces composited by OpenWF-C.
- **Android:**
  - retained View tree;
  - display lists replayed by RenderThread;
  - Surface/BufferQueue (dequeue, draw, queue, fences);
  - SurfaceFlinger and HWC at vsync;
  - `lockCanvas(dirty)` with copy-back of the rest.

What carries over: lent surface buffers, dirty rectangles with copy-forward,
completion-driven pacing, a fixed small buffer count. IPC, fences,
BufferQueue, SurfaceFlinger and HWC have no counterpart in one address space
with no GPU and no vsync.

### 14.2 Facts about Roundie graphics

- LVGL 9.5 (`main/idf_component.yml`) in PARTIAL mode with two 360×20×2 =
  14,400 B internal DMA strips (`main.c:1544-1563`). One outstanding transfer;
  restart if a completion is missing for 2 s (`main.c:788-818`).
- Full frames took 78.4–81.8 ms, with bus wait 0.48 ms and LVGL rasterisation
  dominating (display-rendering.md:86-104). Those runs used `-Og`; the current
  build is `-O2`/PERF, and display-o2-240-candidate.md reports 35.7 ms for its
  test frame. **The current full-frame figure needs re-measurement (E6-2).**
- Idle with a settled screen does no flushes (display-performance.md:183).
- No TE: tearing cannot be excluded.
- Flash writes do not stall PSRAM in this image (`mmap_remain=0`). Adding a
  Flash mmap would bring the stall back.
- Internal heap free before launch: about 107–110 kB. PSRAM free: about
  7.0 MB.
- ABI 3 draws through retained widgets and a copied, generation-checked FIFO
  (capacity 12, batch 4). LVGL callbacks are system functions.
- The watch-face platform already uses the right resource pattern: a worker
  loads into PSRAM and hands over through a one-slot mailbox
  (watch-face-platform.md).

### 14.3 Candidate models

Estimates are arithmetic, not measurements. A full RGB565 frame is 259,200 B.
At 4 lanes and 26.667 MHz it takes about 19.4 ms on the bus.

| Model | Memory | Main cost or risk | Verdict |
|---|---|---|---|
| A. Direct framebuffer (DSA-like) | 259 KB, PSRAM only | Bypasses LVGL, so system overlays (edge back, alerts) need an abort protocol; DMA from PSRAM unverified | COMPLEX for 1.0 |
| B. Retained mode (LVGL objects by handle) | LVGL pool | Works; but batch 4 per iteration moves multi-object frames out of step | Right for `ui` (sprite/image widget), not `draw` |
| C. Command buffer replayed by the GUI | none | Rasterisation moves to core 0, already the bottleneck; replayed once per strip (up to 18) | Later as a `ui` chart/path widget; COMPLEX as `draw` 1.0 |
| **D. Lent PSRAM surface composited by LVGL as an image** | 259 KB per frame, no extra SRAM | App rasterises on core 1; GUI copies into the strips | **Recommended** |
| E. Dirty rectangles | — | Needed with D; two frames need copy-forward or a full-redraw rule | Part of D |
| F. App renders strips on request | — | The GUI would wait for application code | Reject |
| G. Multiple surfaces, z-order, compositor | — | LVGL already composes the system overlays | Reject (no SurfaceFlinger) |
| H. DMA straight from the app frame | saves one copy | Alignment and cache writeback unverified | Later optimisation, system's choice (§10.2) |

Estimate for D at full frame: about 25–35 ms (28–40 fps). Sprite-sized
updates are negligible. This must be measured (E6-2/E6-3).

### 14.4 Contract (proposal)

The ABI contains fixed-width types only, no LVGL or FreeRTOS types. Every
call runs on the executor and never blocks.

```c
typedef struct { int16_t x, y; uint16_t w, h; } rep_draw_rect_t;
typedef struct {
    uint32_t struct_size;
    uint16_t width, height;   /* logical, within the view */
    uint32_t format;          /* RGB565; others by describe() */
    uint8_t  frames;          /* 1 or 2; max from describe() */
    uint8_t  reserved[3];
} rep_draw_surface_desc_t;
typedef struct {
    uint32_t struct_size, frame_id, flags;
    uint16_t width, height;
    uint32_t stride_bytes;
    uint8_t *pixels;          /* lent: valid from acquire until submit */
} rep_draw_frame_t;

int32_t (*describe)(uint32_t instance, rep_draw_info_t *out);
int32_t (*surface_create)(uint32_t instance, const rep_draw_surface_desc_t *d, rep_handle_t *out);
int32_t (*frame_acquire)(uint32_t instance, rep_handle_t surface, uint32_t flags, rep_draw_frame_t *out);
int32_t (*frame_submit)(uint32_t instance, rep_handle_t surface, uint32_t frame_id,
                        const rep_draw_rect_t *dirty, uint32_t count);
/* close: core handle_close. Event REP_DRAW_EVENT_FRAME_DONE (completion class). */
```

**Semantics:**
- `frame_acquire` returns `BUSY` when no frame is free. The frame holds the
  last submitted image: the system copies forward the previous dirty union,
  unless the caller passes `DISCARD` and redraws everything.
- `frame_submit` hands the frame back. A second submit while one is pending
  returns `BUSY` (§12.5).
- `FRAME_DONE` arrives exactly once per submit. It means "LVGL has read the
  frame and the strips are queued", **not** "visible on glass" (there is no
  TE).
- With the screen off or the application suspended, frames complete at once
  with `NOT_PRESENTED`.

**Execution:**
- **Application side:** all rasterisation runs in application code on the
  executor. The SDK may provide statically linked fill/blit helpers.
- **Submit:** records the frame and its dirty rectangles in a one-slot
  mailbox and returns.
- **GUI side:**
  - before `lv_timer_handler`, latch the frame into an `lv_image` and
    invalidate the dirty rectangles;
  - on render-ready, release the frame and post `FRAME_DONE`;
  - no new task, no extra SRAM, no new DMA path;
  - the GUI never calls application code.
- **Lifecycle:** frames are system memory under §10.1 rule 4. The GUI detaches
  the image in its teardown acknowledgement before step 8 frees the frames.
- **Resources (E6):** I4/I8 images prepared by a system worker into PSRAM,
  referenced by handle, never through Flash mmap.

**Do not build:**
- a compositor, BufferQueue or fences;
- more than one surface per instance;
- LVGL callbacks into the application;
- application strip rendering;
- direct SPI from the application frame in 1.0.

**Decisions needed before implementation:**
1. **Sequencing with `ui`.** ABI 4 has no `ui` and no `input`. Either:
   - (a) `draw` 1.0 creates a view-sized surface on its own (`canvas_attach`
     moves to a later `ui` `CANVAS`), and `input` 1.0 (pointer gestures in
     the surface, §12.4) lands with it; or
   - (b) ABI 4 `ui` first.

   *Recommendation:* (a). It exercises lent buffers, completion pacing and
   teardown, the parts of the foundation nothing has tested yet, with the
   least new surface. A game needs `input` anyway.
2. **Copy-forward cost.** Copy-forward on acquire is the application's own
   CPU time (up to 3–6.5 ms for a full frame, estimate). Decide whether it is
   exempt from the §13 criterion of under 1 ms per ABI call.
3. **Frame quota.** One frame (259 KB) is far above the 4 KiB
   `heap_quota_bytes` placeholder. Use a separate `draw` quota in
   `describe()`.

## 15. Future platforms (ESP32-P4, ESP32-S31)

**Fact:**
- The public layout is checked on `rv32 ilp32/ilp32f` and LP64.
- Calls take only 32-bit scalars and pointers; 64-bit values go by pointer;
  there are no by-value structs.
- All targets are little-endian.
- No public type is Xtensa-, FreeRTOS-, LVGL- or board-specific.

The exceptions are hardware-derived constants (D9) and `warmup_ms` described
"at 16 kHz" (`rep4_audio_in.h:51`).

**Xtensa-specific implementation (not ABI):**
- the loader handles only `R_XTENSA_RELATIVE`;
- the descriptor callback check assumes a 3-byte instruction
  (`manager.c:2228`);
- the SDK build uses `-mlongcalls` and an Xtensa ld workaround
  (`sdk/cmake/Rep4App.cmake`);
- the executor stack guard relies on the S3 cache MMU page;
- RISC-V call-site test T11 is PENDING.

None of these needs a header change. Either scope the freeze to Xtensa plus
desktop, or run T11 first.

**Isolation (interpretation).** The ABI already permits a later call gate
(PMP/MPU plus a trap stub behind per-instance tables):
- applications reach the system only through `const` tables;
- arguments are copied;
- no service registers application callbacks;
- workers never write application memory;
- context and event pointers are valid only during the call.

Keep it possible by fixing D6 (explicit text lengths), stating that event and
context pointers may be per-call copies, and keeping lent buffers
allocator-placed (§10.2). Nothing requires a redesign.

**Architecture split.** The board HAL, the platform port, the pure core and
the desktop port are already separate (§3.1). P4's extra cores and its 2D DMA
(PPA) would change only the GUI side of §14, not the contract. ESP32-S31
details are unassigned (§4.1) and **UNVERIFIABLE**.

## 16. Required before freezing ABI 4

These come in addition to the open §17 F4–F8 items:

Status of items 1–8 (EABI-F, 2026-12-17; host tests and mutation checks,
board validation of the firmware changes PENDING):

1. **D3:** one terminal-event rule written into §7.3/§8.2; unused kinds
   reserved or produced. **DONE** (`f538a12`): COMPLETED + status + reason;
   SERVICE_STATE, AVAILABLE, REVOKED, EXPIRED reserved.
2. **D2:** a major range per manifest declaration, matched in `service_get`.
   **DONE** (`5d7678a`).
3. **D7:** decide optional descriptor callbacks; test NULL handling in
   `descriptor4_valid`. **DONE** (`ec350fa`): start and on_event required.
4. **D4:** decide suspend (trigger or "may stop instead"), recorded.
   **DECIDED** (user, 2026-12-10): suspend stays; its first real trigger is
   still to be found (device-services §8.3).
5. **D8:** one service-ID width (16-bit) in §4. **DONE** (`f538a12`).
6. **D9:** pending policy values out of the headers (into
   `describe()`/`limits`) or labelled informative. **DONE** (`f538a12`):
   chunk sizes in `describe()`, the rest labelled informative.
7. **X1, X2:** stream FIFO and holds: remove, or record their first user.
   **DECIDED** (user, 2026-12-10): kept until draw and input (E6) are
   evaluated; removed before the freeze if still unused. **CLOSED** (user,
   2026-12-29): the stream FIFO is removed; holds stay, used by `draw`.
8. **D1:** per-service ops at registration. This is not ABI, but it fixes the
   teardown and suspend order the freeze certifies, and motion's lazy release.
   **IMPLEMENTED** (§8 D1 status).
9. **D5 / §14.4:** at least one UI-path service (`draw` + `input`, or `ui`)
   running on the board before the freeze, so lent buffers, gesture records
   and the payload size are tested.
10. **§15:** T11 on RISC-V, or a freeze explicitly scoped to Xtensa plus
    desktop.
11. **Per service, before that service's major 1 freezes:**
    - D6 for storage;
    - D10 for `audio_out`;
    - D12 documentation fixes.

## 17. Optional changes

**Performance and energy (no ABI change, recommended next):**
- P1–P4: notification-driven GUI, `system_worker`, `io_worker` and idle
  executor;
- P6: measure, and if confirmed keep the executor subscribed to the task
  watchdog;
- P5: choose the yield;
- P9: storage usage cache.

**SDK convenience (no ABI):** an inline header with:
- a typed service getter (`service_get` + cast + header check);
- a checked payload copy;
- a default no-op callback set;
- a bound `{core, instance}` context.

Link a small libc subset through `Rep4App.cmake`.

**Internal refactors:**
- T1 split `manager.c`;
- T2 `rep4_session` helper;
- T3 move workers out of `main/` and diagnostics into their own component;
- T4 one shared "configure services";
- T5 clock type into `roundie_time`/`roundie_platform`;
- T6 shared argument check.

**Symbian practice:**
- a fail-Nth-allocation sweep in host tests;
- `outstanding > 0` after an orderly stop as a test failure.

**ABI niceties:**
- `describe()` for storage and power;
- one state-read verb;
- drop duplicated motion bits;
- an `audio_out` low-watermark event (minor 1).

## 18. Proposed roadmap update (proposal; `roadmap.md` unchanged)

Current order (roadmap.md:238): E0 → EABI → E1 → E2 → E4a/b/c → E3 → E5 →
decision → E6 and/or E7 → E8. E4c, E4d, E5 and E5a are done on the 1.85B.

Proposed next steps:

1. **E5b: idle discipline (new, S–M).**
   - Scope: P1–P4 and P6. No ABI change.
   - Gate:
     - idle wakes per second per task measured before and after (SystemView
       method of performance-tracing.md);
     - no regression of the E5a latencies or the GUI gap;
     - idle current measured if a meter is available, otherwise PENDING.
   - Rationale: the cheapest, largest step toward the Symbian half; a
     precondition for automatic sleep.
2. **EABI-F: pre-freeze contract cleanup (new, M).**
   - Scope: §16 items 1–8 and the D12 documentation fixes.
   - Gate: host tests, mutation checks for the changed checks (manifest
     range, NULL callbacks), all 6 variants and the desktop build.
3. **E6, revised: `input` 1.0 + `draw` 1.0 per §14.4.**
   - Order: experiments E6-1/E6-2 first, then the contract, then the
     implementation.
   - Gate: existing E6 gate plus E6-3–E6-5 (§19).
   - The ABI 4 `ui` (E2 rebased on ABI 4) follows, or precedes, per decision
     §14.4/1.
4. **ABI 4 freeze, after 1–3 and §17 F4–F8.**
   - Then E7a/b/c and E8 as planned.
   - E1 (`random`) can go any time; it is small and independent.

## 19. Unverifiable items and pending experiments

| Item | Method | Criterion |
|---|---|---|
| P6: TWDT add/delete cost per step | SystemView or esp_timer around `esp_task_wdt_add/delete` on the 1.85B | Cost recorded; fix if over 10 µs |
| P10: GUI gap during gauge restore, OTA, package validation | RP1 GUI gap counters during each | Recorded; ≤ 51 ms (E0) or fixed |
| E6-1: PSRAM bandwidth under XIP | memcpy 259,200 B PSRAM→PSRAM/SRAM on core 1, GUI idle and rendering, 50 samples | Recorded; GUI full-frame worse by at most 10 % |
| E6-2: Canvas present cost on the current `-O2` build | `lv_image` on a PSRAM RGB565 buffer: full, 32×32, 4 rectangles; repeat the native-UI baseline first | Full frame ≤ 40 ms, sprite ≤ 5 ms, 0 transfer errors |
| E6-3: Pacing | Test application, 1 and 2 frames, `DISCARD` vs. copy-forward, 60 s | `FRAME_DONE` once per submit; navigation gap ≤ 33 ms; edge-back works |
| E6-4: Concurrent load | E6-3 plus `audio_out`, `audio_in`, IMU, a 512 KiB write | No audio under/overruns; IMU loss unchanged; GUI gap ≤ 51 ms; `mmap_remain` 0 |
| E6-5: Teardown | 50 stop/unload cycles at random frame states, plus suspend | acquired = released + reclaimed; PSRAM back to baseline |
| Tearing (optional) | Camera at 240 fps on a moving bar | Recorded; TE stays off until GPIO18 is probed |
| Idle current | Meter on the battery line, before and after E5b | Recorded (M8-B §9 PENDING) |
| Stack-monitor hits (T7) | Root cause and cost per hit | Cause identified |
| Per-component SRAM (T8) | Heap and stack attribution per component on the 1.85B | Budget table recorded |
| RISC-V call sites (T11) | Per §16 | Pass, or the freeze scoped |
| 1.75C | — | BLOCKED (no board) |
