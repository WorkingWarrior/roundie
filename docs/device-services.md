# Device services for applications (ABI 4)

Normative contract of the ABI 4 foundation and the device service catalog.
Services are implemented in stages ([roadmap](roadmap.md)). This document
fixes the foundation they share, so that adding or extending a service, or
supporting another board or chip, does not need another ABI generation.

**Status (2026-12-08).** The user accepted the 17-service catalog, the service
IDs and the five §9 decisions of the first draft, with the requirements listed
in §0.2. The architecture review below revised the draft. **ABI 4 is not
frozen**; §17 lists the conditions. No firmware service has been implemented
for ABI 4.

## 0. How to read this document

### 0.1 Labels

| Label | Meaning |
|---|---|
| **VERIFIED** | Confirmed by code (file:line) or by a test run, named in place |
| **SPECIFIED** | Design decision; normative for ABI 4 implementations and applications |
| **PENDING** | Needs a hardware test or measurement; method and criterion given |
| **BLOCKED** | Must be resolved before ABI 4 can be frozen (§17) |

"Must", "must not" and "may" are normative in SPECIFIED text.

### 0.2 Accepted requirements (user decision, 2026-12-08)

1. Service IDs are permanent and never reused.
2. The microphone has a mandatory system recording indicator and a global
   switch that applications cannot bypass. §7 states the scope of that
   guarantee: it holds on every path through the SDK and the system, and a
   native application that programs hardware directly is outside it.
3. Applications may request keep-screen-on, brightness and sleep inhibition.
   The system keeps overriding control (§11).
4. The microphone stage comes after E4c, with one shared arbitration for audio
   input and output (§12.7, roadmap).
5. Resource limits and queue depths are set by measurement and readable at
   runtime (`core.limits`, service descriptors).

## 1. Goals, non-goals, trust

Goals:

- Applications can use every peripheral of the device that is useful to them,
  through system services, without knowing the board.
- One foundation (ABI 4) carries independently versioned service contracts.
- The system arbitrates shared resources, attributes every resource to an
  application instance and reclaims everything without the application's
  cooperation.

- **Portability (user decision, 2026-12-08).** The public ABI does not depend
  on ESP-IDF, FreeRTOS, LVGL, the processor architecture or the board. The
  source of a correctly written application builds for every supported device
  after recompilation for its binary target (§4.1).

Non-goals (REP §§1.4, 4–10, AGENTS.md): no bus, register, GPIO, driver, LVGL,
FreeRTOS or ESP-IDF object in the ABI; no background execution of an unloaded
ELF in the current implementation (§14); no process isolation now. The trust
model is in §7; §7.4 keeps a future sandbox possible.

## 2. Verified baseline (firmware at `fa9093c`)

| # | Fact | Evidence |
|---|---|---|
| V1 | ABI 1–3 ELFs import table getters by name; the allowlist is five names, checked per declared ABI in three places. | `validate.c:44-62`, `manager.c:662-681` |
| V2 | An unresolved import refuses the ELF at install and launch. | `validate.c:201`, `manager.c:680` |
| V3 | `.rep.abi` accepts ABI 1, 2, 3; entry selection falls through to v3 and the start path to v2 for any other value. | `validate.c:138, 207-208`, `validate_x86_64.c:290, 338`, `manager.c:1207` |
| V4 | Every getter is exact-version (`required_version != V1` → NULL) and every struct check is `struct_size != sizeof`. | `manager.c:408, 461, 477, 527, 602, 310, 1220`; `bridge.c:178, 304, 386` |
| V5 | ABI calls are accepted only on the executor, inside a callback, for the current instance. | `manager.c:212-216` |
| V6 | Instance ids are a per-boot `uint32` counter, refused at `UINT32_MAX`. Timer and UI handles are global per-boot counters; audio stream handles wrap (skipping 0). | `manager.c:161-172, 417-422`; `bridge.c:326-343`; `audio.c:428-433` |
| V7 | No worker, GUI or DMA path touches application memory: UI text, PCM and the blob are copied on the executor. | `manager.c:278, 513, 571`; `resource-manager.md` |
| V8 | An exception or stack-guard hit in an ELF panics and restarts the device; a crash record survives in RTC no-init memory. A callback that does not return trips the task watchdog (10 s) and restarts. No forced unload exists. | `executor_stack.c:209`, `executor.c:89-113`, `main.c:1168-1189`, `sdkconfig.defaults` |
| V9 | Teardown runs on the executor between callbacks, so no ELF frame is on the stack at unload. The UI destroy acknowledgement is retried without bound; the audio release gives up after 200 ms and proceeds (safe because the ring holds copies). | `manager.c:779-864, 998`; `bridge.c:477-528`; `audio.c:484-513` |
| V10 | SUSPEND/RESUME exist in the runtime, discard queued events and pause the timer, and are triggered only by the diagnostics protocol. The launcher and PowerManager unload instead. Audio is not closed on suspend. | `manager.c:1024-1034`; callers: `elf_diagnostics.c:256` only; `launcher.c:413` |
| V11 | Light sleep ends any foreground application and relaunches Home afterwards; a running app never blocks sleep. Light sleep is entered only on explicit request (power menu, RW1). Audio busy refuses sleep. | `power-management-m8-b.md` §"Behaviour change"; `power.c:139-159`; `power_manager.c` `park_home` |
| V12 | Power inhibitors: 8 slots, kinds CPU_AWAKE / DISPLAY_AWAKE / NO_DEEP_SLEEP, 10 min maximum, no renewal, no application owner; expiry is logged as a leak. No low-battery or charging policy exists. | `inhibit.h:17-26`, `inhibit.c:36-109`, `power_manager.c` |
| V13 | Both boards have an ES7210 microphone ADC on the same MCLK/BCLK/LRCK as the ES8311 output codec; no microphone driver exists. Both have a QMI8658 without a driver. 1.85B: BQ27220 gauge, PCF85063 RTC, microSD slot. 1.75C: AXP2101 (voltage, percent, charging only), no RTC, no card slot in the audit. | `hardware-audit.md`, `hardware-audit-1.75c.md`, 1.75C `board.c:757` |
| V14 | The existing REP headers (v1–v3) do not compile as C++ (`_Static_assert` at namespace scope, no `extern "C"`); `rwf_face_v1.h` uses `requires` as a member name, a C++20 keyword. | g++ 15 and host g++, this review |
| V15 | The ELF validator checks structure, relocations and import names only; `.text` is arbitrary machine code, loaded into PSRAM in the firmware address space. The stack guard detects overflow only and its fault path is untested on a board. | `validate.c:149-157`, `idf/executor_stack.c:1-28` |

## 3. Versioning

### 3.1 Two layers (SPECIFIED)

**Foundation (ABI generation 4).** The things the loader and every service
share: the ELF entry convention, the application descriptor, the callback
context, the event record, the status-code space, handle rules, the service
table header, the struct-extension rules (§4) and the `core` service. Only an
incompatible change to one of these creates ABI 5.

**Service contracts.** Each service has a permanent ID and a contract
identified by `(service_id, major, minor)`:

- `major` changes only for an incompatible change; it selects a different
  table type (`rep_audio_out_v2_t`).
- `minor` counts compatible revisions of one major; the table's `struct_size`
  says which members exist.

Adding a service, or a minor revision of one, changes nothing in the
foundation and no existing binary.

### 3.2 No imports: services are obtained at run time (SPECIFIED)

An ABI 4 ELF imports **no symbol**. It defines `rep_app_entry_v4(const
rep_core_v1_t *core)` and the `.rep.abi` metadata. It obtains every other
service with `core->service_get(instance, service, major, min_minor, &table)`.

Reason: an unresolved import refuses the whole ELF (V2). With one symbol per
service, an application that could run without a microphone could not even
load on firmware that lacks `rep_audio_in`, and a removed getter would break
every installed application. Run-time lookup lets an application degrade, and
lets firmware drop or replace a major without breaking the loader. The ELF
validator for ABI 4 refuses any undefined symbol, which also removes the
three-place allowlist (V1) from ABI 4.

**Scope of "no imports" (user decision, 2026-12-08).** `service_get` is the
primary way to reach services. "No imports" means no unresolved dependency on
firmware symbols. It does not restrict the toolchain, static libraries
(libc, libgcc helpers such as `__udivdi3`, libm) linked into the ELF, or
relocation types the loader supports. Today's v1–v3 examples link with
`-nostdlib`, so compiler helpers appear as imports and are refused
(`tests/elf_compat_probe.c`); ABI 4 applications link those helpers statically.

**Linking libgcc (VERIFIED 2026-12-08, GNU ld 2.45 of `esp-15.2.0_20251204`).**
A `-shared` Xtensa link that pulls a libgcc member such as `_udivdi3.o`
aborts inside ld ("double free or corruption"); discarding `.eh_frame` with a
linker script fails instead with an internal error in
`elf_xtensa_finish_dynamic_sections`. The member's `.eh_frame` triggers it
(removing that section from the extracted object makes the link succeed).
The build recipe in `examples/rep4_probe_elf/CMakeLists.txt` therefore links
in three steps: a partial link (`-r`) of the application objects with
`-lgcc`, removal of `.eh_frame` (ABI 4 has no unwinding), then the `-shared`
link. The result has zero undefined symbols, `__udivdi3` as a local symbol
and only `R_XTENSA_RELATIVE` relocations. This is a toolchain workaround,
not an ABI rule; the SDK build module `sdk/cmake/Rep4App.cmake`
(`rep4_add_app`, C and C++, used by `examples/rep4_diag_elf`) adopts it until
a fixed toolchain is pinned.

This replaces, for ABI 4, the roadmap EABI decision "verified imports declare
SDK use". Use is declared in the manifest instead (§3.5), and the checks at
install, launch and call keep the same strength (none of them is isolation, §7).

### 3.3 Negotiation (SPECIFIED)

`service_get(service, major, min_minor, &table)` returns:

| Result | Condition |
|---|---|
| `REP_OK`, table with `minor >= min_minor` | contract supported, service present, permission granted |
| `REP_ERR_UNSUPPORTED` | firmware does not implement this major, or implements only a lower minor, or the device lacks the service |
| `REP_ERR_DENIED` | not declared in the manifest, `major` outside the declared range, refused by the user, or disabled globally |
| `REP_ERR_UNAVAILABLE` | present and permitted, but held by the system or faulted; check `service_info` again later |

`service_info()` distinguishes the cases precisely (major range, minor, state,
permission, features) without obtaining a table. Precedence when several
apply: UNSUPPORTED, DENIED, UNAVAILABLE, BUSY. A table, once returned, stays
valid for the life of the instance, even if the service becomes unavailable;
its calls then return `REP_ERR_UNAVAILABLE`.

An application that wants an optional member of a newer minor requests the
oldest minor it can run with and tests the member:

```c
#define REP_HAS(table, member) \
    (offsetof(__typeof__(*(table)), member) + sizeof((table)->member) <= (table)->header.struct_size)
```

(`__typeof__` is accepted by GCC and Clang in C11 and C++ modes; the public
header will also provide a portable form taking the type name.)

### 3.4 Compatible and incompatible changes (SPECIFIED)

Compatible (same major, `minor + 1`):

- append a function to a table, or a field to a data struct (§4.3);
- add a feature bit, an event kind, a status reason, a flag on input;
- widen an accepted range.

Applications must ignore unknown event kinds, unknown output flag bits and
unknown reasons, and must treat unknown negative status codes as failure.
Firmware must refuse unknown input flag bits and non-zero reserved input
fields with `REP_ERR_INVALID`; this is what lets an application probe a newer
flag safely.

Incompatible (new major): removing or reordering members, changing a type,
unit or meaning, narrowing a range, making an optional behaviour mandatory.

### 3.5 Manifest declarations (SPECIFIED; part of RPK2)

```text
requires: list of (service, major_min..major_max, min_minor, feature_mask)   hard requirements
uses:     list of (service, major_min..major_max, min_minor)                optional use
permissions: bitmask (MIC, NETWORK, REMOVABLE_STORAGE)       consent, §7.3
```

- **Where (architectural decision, 2026-12-08, reversible until the freeze).**
  The declarations live in the ELF's `.rep.abi` section, whose layout is
  `rep4_manifest_header_t` followed by `count` `rep4_service_decl_t`
  (`include/rep/rep4.h`, macro `REP4_MANIFEST`). The ELF is therefore
  self-describing: the validator checks the structure (magic, ABI 4, exact
  size, count 1..32, strictly ascending services, known permission and flag
  bits, zero reserved fields, no feature bits on optional use, a required
  `core` declaration first) wherever an ELF is validated, and RPK2 copies the
  same record instead of defining a second format. Whether the device meets
  each requirement is a launch check, not a structural one.
- **Major ranges (user decision 2026-12-10, D2; IMPLEMENTED 2026-12-17).**
  Each declaration names the range of majors the application actually
  supports, `major_min..major_max` (two `uint8_t`, 1 ≤ min ≤ max; a single
  major is min = max, which `REP4_REQUIRE`/`REP4_USE` produce;
  `REP4_REQUIRE_RANGE`/`REP4_USE_RANGE` give a range). Minor semantics:
  `min_minor` and the feature mask state what the application needs from
  `major_min`; every newer major in the range is supported from its minor 0
  with no required feature bit, because a new major restates the whole
  contract (§3.4, §3.6). A REQUIRED declaration launches when the firmware
  offers at least one major of the range on those terms and holds its
  permission. `service_get` accepts any major in the range and refuses one
  outside it with `REP_ERR_DENIED`; the application asks for the majors it
  supports, newest first, and uses the table it receives.
- Manager refuses transfer when a `requires` entry cannot be met on the
  device; firmware checks again at install and at launch.
- **RPK2 (IMPLEMENTED, EXPERIMENTAL; host only).** ABI 4 packages carry a
  byte-for-byte copy of the `.rep.abi` record after the RPK1 manifest
  (docs/package-format.md). Staging, installation and launch check the copy
  against the ELF and the REQUIRED declarations against the firmware's service
  table with the same function the runtime uses at load
  (`roundie_elf_manifest_supported()`). Pending: Manager's pre-transfer check
  (needs the device's service list in the protocol) and runtime permission
  consent (§7.3).
- `service_get` for a service in neither list returns `REP_ERR_DENIED`
  (`REP_PERM_NOT_DECLARED`). This keeps the declaration honest for
  cooperating applications and lets Manager show what an application uses.
- A requirement is about the device (hardware, contract); a permission is about
  consent. They are never merged.

### 3.6 Deprecation and removal (SPECIFIED)

- A major, once released in firmware, is supported for at least the rest of
  that firmware's ABI generation. `service_info` reports `major_min..major_max`.
- Deprecation is announced by `REP_SVC_F_DEPRECATED` in the service's feature
  word and in Manager. Removal of a major is allowed only at a firmware release
  that also bumps the RPK2 compatibility list; installed applications that
  `require` it are then reported by Manager before the update and refused at
  launch with a clear reason. Applications that only `use` it get
  `REP_ERR_UNSUPPORTED` and degrade.
- The foundation is never removed silently: firmware keeps executing ABI 1–3
  ELFs (§3.8) and will keep ABI 4 for the life of ABI 5, if one ever exists.

### 3.7 Old and new combinations (SPECIFIED)

| Application | Firmware | Result |
|---|---|---|
| ABI 4, requires service S v1.0 | newer, S v1.3 | runs; sees a longer table; ignores new kinds |
| ABI 4, requires S v1.3 | older, S v1.1 | refused by Manager and at install/launch, with the reason |
| ABI 4, uses S v1.3 | older, S v1.1 | runs; `service_get(S,1,3)` → UNSUPPORTED; asks `(S,1,1)` or degrades |
| ABI 4, uses S v2 | newer that dropped S v1, has v2 | fine; the app asked for v2 |
| ABI 4, requires S v1 | newer without S v1 | refused at launch, reported by Manager before the update |
| ABI 4 | firmware with ABI 1–3 only | refused by the existing validator (V3); a negative test must prove it is not routed to v3 (§16) |
| ABI 1–3 | ABI 4 firmware | unchanged path (§3.8) |
| built for xtensa-esp32s3 | RISC-V firmware | refused: binary target mismatch (§4.1) |

### 3.8 ABI 1–3 (SPECIFIED)

The v1–v3 getters, structures, exact-size checks and return conventions stay
unchanged and are never extended. ABI 4 services are not reachable from an
ABI 1–3 ELF. The loader's ABI dispatch becomes one table `{abi, entry symbol,
allowed imports, start path}` read by the validator and the resolver (fixes the
fall-through in V3); the v1–v3 rows are copied verbatim and the existing v1–v3
tests and example apps must pass on firmware that adds ABI 4.

## 4. Binary layout and portability

### 4.1 Source portability and binary targets (SPECIFIED)

- **Source portability:** an application that uses only the SDK headers and the
  documented services builds unchanged for every supported target.
- **Binary compatibility** exists only within one **binary target**: ISA, ABI
  variant and floating-point ABI. An RPK2 package names its target; the device
  refuses others. Xtensa binaries never run on RISC-V or the reverse.
- Binary targets (names are stable identifiers):

| Target | Status |
|---|---|
| `xtensa-esp32s3` (LX7, windowed ABI) | current |
| `linux-x64.rep1` (desktop runtime, System V LP64) | current, development |
| `riscv32-ilp32f` (rv32imafc and extensions as the chip offers) | **PENDING**: candidate for ESP32-P4; extension set and loader relocation support to be verified on hardware and with the pinned toolchain |
| `riscv32-ilp32` | **PENDING**: candidate for soft-float RISC-V chips |

ESP32-S31 is listed by the user as a future target; its ISA details are not
verified in this repository, so no target name is assigned to it yet. A
package can carry one ELF per target once RPK2 has a section directory (E6);
until then one package targets one binary target.

### 4.2 Data structs and native structs (SPECIFIED)

- **Data structs** carry values only: fixed-width integers and `char` arrays
  (UTF-8). They have **one layout on every target**, including LP64 hosts and
  i386. Event, info, limits, request and result structs are data structs.
- **Native structs** contain pointers: service tables, the descriptor. Their
  layout follows the target's pointer size; it is asserted per data model
  (ILP32, LP64).
- A data struct never contains a pointer. Buffers are passed as `(pointer,
  length)` function arguments.

### 4.3 Struct rules (SPECIFIED)

1. Types: `uint8_t`, `uint16_t`, `uint32_t`, `int32_t`, `uint64_t`, `int64_t`,
   `char[N]`. Never C `enum`, `bool`, `float`, `double`, `long`, `size_t`,
   `intptr_t`, bit-fields or `__attribute__((packed))`. Enumerations and flags
   are `#define` constants of a fixed-width field type.
2. 64-bit members sit at offsets that are multiples of 8, and a struct with a
   64-bit member has a size that is a multiple of 8. (i386 aligns `uint64_t`
   to 4 inside structs; this rule makes all offsets agree anyway. VERIFIED by
   the conformance check, §16.)
3. Padding is explicit (`reserved` members). Reserved members are zero on
   write; firmware refuses non-zero reserved **input** with `REP_ERR_INVALID`;
   applications ignore reserved **output**.
4. **Extension.** Every request, result and info struct starts with
   `uint32_t struct_size`:
   - input: the caller sets its compiled size; firmware accepts any size not
     smaller than the first version of that struct, reads the prefix it knows,
     and requires any bytes beyond its own size to be zero (else
     `REP_ERR_UNSUPPORTED`);
   - output: the caller sets the size of its buffer; firmware writes
     `min(caller, firmware)` bytes, zero-fills the rest of the caller's struct
     and stores the number of bytes written in `struct_size`;
   - members are only appended; the tail padding of an older version is never
     reused.
   - The application descriptor (`rep_descriptor_v4_t`) is input under this
     rule: `struct_size` at least the first version's, a multiple of 4, at
     most 256 bytes and inside the loaded image, and every byte beyond the
     firmware's size zero, else the launch fails with
     `application-descriptor`. A callback appended within ABI 4 is therefore
     optional: zero means absent, and an application that sets it runs only on
     firmware that knows it. (Decision 2026-12-09, closing the review item of
     F1; `manager.c` `descriptor4_valid`, host-tested.)
5. Tables start with `rep_table_header_t {service, major, minor, struct_size,
   reserved}`; members are only appended within a major (§3.3 `REP_HAS`).
6. The event record (§9.1) is fixed at 64 B for the whole ABI 4 generation; it
   is not extended by `struct_size`. Per-kind payloads (24 B) are data structs
   defined in each service header, each with its own size assertion.
7. Byte order: native. All current and candidate targets are little-endian;
   a big-endian target would be a new binary target with its own SDK build.
   Persistent and transmitted formats (RPK2, storage blobs, protocols) define
   little-endian explicitly. PCM passed through the ABI (`audio_out` writes,
   `audio_in` reads) is native-endian `int16_t` like every other ABI value,
   which is little-endian on every supported target; the service headers say
   "native byte order" in the same sense (D12, 2026-12-17).
8. **Service IDs are 16-bit (D8, 2026-12-17).** A service ID is a `uint16_t`
   value, as in `rep_event_v4_t.service` and `rep4_service_decl_t.service`.
   The wider `uint32_t` fields and arguments that carry one
   (`rep_service_info_t.service`, `rep_table_header_t.service`, the `service`
   argument of `service_info` and `service_get`) hold values 1..0xFFFF only;
   a value above 0xFFFF names no service (`REP_SVC_ABSENT`,
   `REP_ERR_UNSUPPORTED`). The `REP_SVC_*` constants are all below 0x8000.

### 4.4 Calls (SPECIFIED)

- Every table function returns `int32_t` status (or a non-negative count) and
  takes `uint32_t instance` first.
- Arguments are only `uint32_t`, `int32_t` and pointers. No struct, `uint64_t`,
  float or variadic argument or return by value. 64-bit values and structs go
  through pointers. (VERIFIED on GCC: a 12-byte struct return uses registers on
  Xtensa and a hidden pointer on RV32, so by-value structs would tie the ABI to
  one toolchain's convention.)
- Every pointer argument has an explicit length or capacity in bytes, must be
  4-byte aligned unless a function says otherwise, and must point into the
  application's loaded image, an SDK allocation of the instance, or the
  stack of the callback that is making the call. Firmware never keeps an
  application pointer after the call returns (§10), so a local variable is a
  valid argument for every call, including the `submit` of an asynchronous
  operation (its input is copied at submission). The stack check accepts
  only the frames between the callback's entry and the service function;
  a pointer into a system frame above the callback is refused with
  `REP_ERR_INVALID`. (Decision 2026-12-08, replacing the v3 rule that
  refused the executor stack; ABI 1–3 keep the old rule.)
- The only application function pointers are the descriptor callbacks. No
  service registers a callback; everything is delivered as an event. Firmware
  checks that every non-NULL descriptor callback lies in the loaded executable
  range (`start` and `on_event` must be non-NULL, §8.3).
- Text is UTF-8 with an explicit length; output text is NUL-terminated within
  its capacity.

**C++ profile of the SDK (2026-12-29, owner's decision).** `Rep4App.cmake`
builds C++ sources as C++20 with `-fno-exceptions -fno-rtti
-fno-threadsafe-statics -fno-use-cxa-atexit`; C stays C11 and the firmware
stays C. There is no C++ runtime and the loader runs no constructors, so:

- Static objects need constant initialisation (`constinit` states it).
- Virtual functions, interfaces and virtual destructors work.
  `rep4_runtime.c` supplies `__cxa_pure_virtual` (it traps).
- `new` and `delete` use the core `alloc`/`release` of the instance, so they
  count against `heap_quota_bytes`. `rep4_add_app` links
  `sdk/src/rep4_new.cpp` into applications with C++ sources; the application
  includes `rep/rep4_heap.hpp` and calls `rep4::heap_bind(core,
  context->instance)` before the first `new`.
  - Each object costs its size, plus the alignment (8 bytes, or more for an
    over-aligned type), plus the core's 16 bytes of bookkeeping.
  - No memory (quota, system memory, a stopping instance, or no
    `heap_bind`): `new (std::nothrow)` returns `nullptr`; plain `new` traps,
    because without exceptions it cannot report and must not return a null
    pointer. A trap is an application crash, which restarts the device, so use
    `new (std::nothrow)` and check wherever running out is possible.
  - `alloc` is refused once the instance is stopping: no plain `new` in
    `stop` or `destroy`. `delete` works there.
  - C++ lets the compiler remove a `new` and `delete` pair and assume that it
    succeeded, and GCC 15.2.0 does. A test of the quota has to store the
    pointer in a `volatile` variable first.
  - `delete` of a pointer that `new` did not return, or a second `delete`,
    traps when the core does not know the block. Blocks never deleted are
    freed at unload, without their destructors.
- These headers were compiled alone with the Xtensa GCC 15.2.0 profile:
  `<array> <algorithm> <atomic> <bit> <bitset> <charconv> <chrono> <compare>
  <concepts> <coroutine> <cstddef> <cstdint> <cstring> <functional>
  <initializer_list> <iterator> <limits> <memory> <new> <numbers> <numeric>
  <optional> <ranges> <ratio> <source_location> <span> <string_view> <tuple>
  <type_traits> <utility> <variant>`. Compiling a header does not make all of
  it usable: whatever needs the C++ library at run time (allocation,
  exceptions, for example `optional::value()`) stays an import, and the
  validator refuses it.

`examples/rep4_cpp_elf` exercises virtual dispatch through constant-initialised
objects, `new` and `delete` through a base with a virtual destructor, a concept, `std::span`, `std::array`, designated initialisers and
`consteval`. It passes the host validator; it has **not** run on a board.

### 4.5 Headers (SPECIFIED)

Public headers compile without warnings as C11, C17, C23, C++17 and C++20 with
`-Wall -Wextra -pedantic`, use `extern "C"`, and use a `REP_STATIC_ASSERT`
macro (`static_assert` in C++, `_Static_assert` in C). Layout assertions cover
ILP32 and LP64. The v1–v3 headers get the same guards in a separate, layout-
neutral change (V14); `rwf_face_v1.h`'s `requires` member is a C++20 problem to
be fixed in RWF's own versioning.

**Policy values in headers (D9, 2026-12-17).** A header constant is either a
contract, which §3.4 then fixes for the major, or marked *Informative* in its
comment: the current firmware's value, which may change without a new minor.
- Informative: the power thresholds, hysteresis and deadbands
  (`REP_POWER_LOW_PERCENT` … `REP_POWER_DEADBAND_DECI_C`; §11 keeps them
  PENDING), the lease durations `REP_POWER_LEASE_GRANT_US`/`_CAP_US`, and the
  audio chunk sizes `REP_AUDIO_OUT_CHUNK_FRAMES`/`REP_AUDIO_IN_CHUNK_FRAMES`.
  The chunk an application must act on is reported by `describe()`
  (`chunk_frames`, in the former `reserved` member of
  `rep_audio_out_info_t` and `rep_audio_in_info_t`; same layout).
- Contract: `REP_STORAGE_NAME_MAX` and `REP_STORAGE_IO_MAX`, the latter as the
  size every major-1 firmware accepts at least (a later minor may accept
  more).

## 5. Discovery, availability, permission, arbitration

Five independent questions, each with one answer channel (SPECIFIED):

| Question | Channel | Values |
|---|---|---|
| Does firmware implement the contract? | `service_info.major_min..major_max`, `minor_of_max` | range |
| Is the function physically present? | `service_info.state`, `features` | `ABSENT`, `PRESENT`, `UNAVAILABLE` (+`reason`) |
| Is it usable right now? | `state == PRESENT` (read again with `service_info`; `SERVICE_STATE` is reserved, §9.1) | — |
| May this application use it? | `service_info.permission` | `NOT_REQUIRED`, `GRANTED`, `NOT_DECLARED`, `DENIED_BY_USER`, `DISABLED_GLOBALLY` |
| Who holds it? | result of `open`/`lease` | `REP_OK` or `REP_ERR_BUSY` |

No `READY` or `BUSY` service state exists: "ready" is `PRESENT` with permission,
and "busy" is an answer to one request, not a property of the service.

Feature bits describe capability, never identity. Numeric capability (ranges,
rates, geometry, channel counts, quotas) comes from each service's
`describe()` data struct. No call returns a board, chip or pin name.

**Baseline profile (SPECIFIED).** Every REP device provides `core`, `ui`,
`display` (state and geometry), `input` (one pointer), `power` (battery state),
`time` and `storage` (blob and private files). An application that requires
only these runs on every REP device of its binary target.

## 6. Units and logical device model (SPECIFIED)

- Display: logical 360 × 360 coordinates and a round visible area described by
  `display.describe()`; the system scales to the panel (1.75C: 466 × 466).
- Motion: display frame (x right, y up, z out of the screen), mg and 0.1
  degree per second (decision, §12.9: `int16_t` holds ±3276 dps at that
  step; mdps would saturate at ±32 dps).
- Electrical: mV, mA; temperature 0.1 °C; percentages 0–100.
- Audio: 16-bit signed PCM; volume as percent of the system level.
- Time: monotonic microseconds (`uint64_t` via out-parameters); wall time as
  local days and milliseconds plus UTC offset.

## 7. Trust model and permissions

### 7.1 What is and is not enforced (SPECIFIED)

A native application is trusted, unisolated code in the firmware address space
(REP §21.1, V15). It can execute any instruction, write any RAM, call any
firmware address and program any peripheral. The SDK cannot prevent that. The
firmware guarantees what happens on the paths it owns.

| Guarantee | Strength |
|---|---|
| SDK calls check owner, handle, permission, quota and state | Enforced on the SDK path |
| Microphone data is never routed by the system to an application while the global switch is off or permission is absent; the ES7210 and I²S RX are kept off | Enforced on the system path |
| The recording indicator is shown whenever the system capture path is active; it is drawn by the GUI on the top layer, with no SDK path to hide it | Enforced on the system path |
| Indicator and switch hold against an application that programs I²S, the ES7210 or I²C directly | **Not guaranteed** |
| Leases are capped, expire and end at STOP; user actions override them | Enforced on the SDK path |
| Manifest declarations match use | Enforced for applications that use only the SDK |
| Stack overflow is detected | Best-effort detection, not isolation (V15) |
| Memory, Flash and peripheral integrity against arbitrary code | **None** |

Against a deliberately hostile application the control is provenance: who
signs and who installs it (REP §21.3–21.4). Manager states this for unsigned
development packages.

### 7.2 Permission set (SPECIFIED)

Only resources with a privacy or cost consequence need a permission:

| Permission | Covers |
|---|---|
| `MIC` | `audio_in` |
| `NETWORK` | `network`, `http`, network use by `media` |
| `REMOVABLE_STORAGE` | the removable volume of `storage` |

Power leases, motion, private storage and all other services need no
permission; they are declared in `uses`/`requires` only.

### 7.3 Consent, checks, revocation (SPECIFIED)

- Consent is given at install: Manager shows the permissions with the package.
  On the device, Settings → applications shows one switch per granted
  permission; Quick Settings has the global microphone switch.
- Checks: install and launch (declarations against the device), `service_get`
  and every `open` (permission state).
- Revocation while running (switch off, per-app toggle off): the system
  invalidates the affected handles first, stops the hardware path, then posts
  the handle's terminal notice (§9.1): `COMPLETED` with the service's
  permission reason. Later calls return `REP_ERR_DENIED`. The application
  keeps running.

### 7.4 Keeping a sandbox possible (SPECIFIED)

No sandbox is implemented. These rules keep one possible later (for example
PMS/PMP regions around the application image, a separate stack and SDK heap,
and a call gate) without changing the ABI:

- The application reaches the system only through tables returned by `core`
  and `service_get`, and the system reaches the application only through
  descriptor callbacks. No ABI function hands the application a pointer to
  system memory other than its own tables and lent buffers (§10.1 rule 4).
- Lent buffers come from an allocator that can place them inside a region the
  application may access; the ABI never promises where they are.
- Application pointers passed to the system are validated against the
  instance's image and SDK allocations (existing v3 rule) and copied, so a
  future gate can check them in one place.
- No ABI type exposes system addresses, tasks, locks or callbacks into system
  code. Tables are `const` and the application must not write to them.
- `service_get` returns tables per instance in principle; today it may return
  shared tables, but applications must not compare table pointers between
  instances or persist them.

## 8. Resources and lifecycle

### 8.1 Handles (SPECIFIED)

- `rep_handle_t` is an opaque, non-zero `uint32_t`, returned only through an
  out-parameter.
- Valid only if its type, slot, generation, owner instance and state all match
  a live entry. Firmware encodes this as `type:4 | slot:8 | generation:20`;
  the encoding is not part of the ABI and applications must not decode it.
- Each slot's generation starts at a random value at boot and advances when
  the slot is released: closed by the application or by instance teardown.
  Revocation and expiry do not advance it, because the handle stays owned and
  valid in state REVOKED or EXPIRED until it is closed. Generations never
  reset per instance. A slot whose next generation would equal its boot value
  (all 2²⁰ used once) is retired until reboot. Free slots are reused least
  recently freed first, which keeps tombstones as long as possible.
  (Implementation: `components/roundie_elf/rep4_handles.c`, T6.)
- Guarantee: a handle of an earlier instance in the same boot is always
  rejected (the owner check); a handle persisted across a reboot is rejected
  except with probability 2⁻²⁰ per lookup, and only for the same slot and type.
  Applications must not persist handles.
- **Revoked is not stale.** A handle the system revokes (preemption,
  permission loss, card removal, expiry) stays owned by the instance in state
  REVOKED until the application closes it or stops. Calls on it return
  `REP_ERR_UNAVAILABLE`; `core.handle_status` gives the reason. `REP_ERR_STALE`
  means a programming error only: a closed handle, another instance's handle,
  or a forged value.
- Closing a closed, revoked, expired or system-detached handle of the same
  instance returns `REP_OK` (idempotent).
- A terminal handle keeps a **tombstone** (final status, reason) until its slot
  is reused; `core.handle_status(handle, &out)` is the only call that accepts a
  tombstoned handle.
- Handle churn exhausting slots is accepted under the trust model (§7.1); it
  denies service, it does not corrupt memory.

### 8.2 Access classes and state machines (SPECIFIED)

Linearization points (**LP**) are under the owning service's table lock; once
an LP is passed, every later call and event observes the new state.

**State read** — no handle, no states. Returns the last system sample with its
`monotonic_us` and `revision`, copied atomically from a system snapshot; never
touches a bus on the executor. Allowed in every state, including `on_stop`.

**Subscription**

| From | Trigger | To | LP / notes |
|---|---|---|---|
| — | `subscribe` | ACTIVE | entry published |
| ACTIVE | suspend | PAUSED | no delivery; does not count toward device demand |
| PAUSED | resume | ACTIVE | one event with `F_GAP` |
| ACTIVE, PAUSED | `close` / STOPPING | CLOSED | generation advanced |
| ACTIVE | service becomes unavailable | ACTIVE | samples stop until available; `service_info` reports it (no event in major 1, §9.1) |

**Session** (exclusive or limited count)

| From | Trigger | To | LP / notes |
|---|---|---|---|
| — | `open` | ACTIVE | device ownership granted under the arbiter lock |
| — | `open` while held by equal/higher priority | — | `REP_ERR_BUSY`; no availability notice in major 1 (§9.1) |
| ACTIVE | `close(drain)` | DRAINING → CLOSED | `COMPLETED` event when drained |
| ACTIVE | `close(now)` | CLOSED | — |
| ACTIVE, DRAINING | higher-priority claim, permission loss | REVOKED | under the service lock, before the hardware is handed over; later calls return `REP_ERR_UNAVAILABLE`; then the terminal `COMPLETED` with the reason (§9.1). A call racing the revoke either completes before the LP or sees REVOKED. Revocation never waits for an application callback |
| REVOKED | `close` / STOPPING | CLOSED | `REP_OK` |
| ACTIVE | suspend | REVOKED(`SUSPENDED`) if the service's table in §12 says so | — |
| any | STOPPING | CLOSED | §8.4 |

**Operation** (REP §6.4 extended)

| From | Trigger | To | LP / notes |
|---|---|---|---|
| — | `submit` | PENDING | record inserted; quota checked; input copied |
| PENDING | worker takes it | RUNNING | — |
| PENDING, RUNNING | `cancel` | CANCEL_REQUESTED | returns `REP_OK` |
| RUNNING, CANCEL_REQUESTED | worker ends | READY(COMPLETED, FAILED, CANCELLED) | terminal compare-and-set; the first terminal state wins |
| READY | delivered | RETIRED | exactly one `COMPLETED` event, `status` = final status |
| READY | STOPPING | RETIRED | not delivered |
| PENDING, RUNNING, CANCEL_REQUESTED | STOPPING or handle closed | DETACHED | the worker still runs it on the system's copies (§10) unless cancellation was requested before; it frees them; no delivery |

`cancel` after READY returns `REP_OK` and the completion is still delivered
once. A completion is delivered exactly once while the instance is RUNNING;
while SUSPENDED it waits in the operation table.

**Lease** (power votes, §11)

| From | Trigger | To | LP / notes |
|---|---|---|---|
| — | `lease(kind, args)` | ACTIVE | capped by policy; absolute deadline set |
| ACTIVE | `renew` | ACTIVE | deadline moved, within the cap |
| ACTIVE | deadline passed | EXPIRED | terminal `COMPLETED`, reason `EXPIRED` (§9.1) |
| ACTIVE | user action, battery or system policy | REVOKED | terminal `COMPLETED` with the reason (§9.1) |
| ACTIVE | suspend | REVOKED(`SUSPENDED`) | not restored; the app requests again after resume |
| ACTIVE | `close` / STOPPING | CLOSED | — |

#### 8.2.1 Operation table (IMPLEMENTED, verified on host only)

`rep4_core` keeps one table of `REP4_OP_SLOTS` (32) operations across
instances. An operation is a handle of type OPERATION with one reserved
TERMINAL record and a system **token** (a nonzero per-boot serial, never
reused) that outlives the handle. The application side (`submit`, `cancel`,
`find`) runs on the executor; workers name the operation only by token, from
any task, through the internal service API in `roundie_elf.h` (not REP ABI):
`roundie_elf_op_begin`, `_should_stop` and `_finish`, all under the runtime
lock.

- `finish` is the single terminal transition (the first wins). It returns
  `REP_OK` when the completion was posted; the service then keeps its results
  until its registered `released(token)` hook runs (the application closed the
  handle, or the instance stopped). Any other result means nobody will read
  them: the worker frees them at once. Each result buffer is therefore freed
  exactly once, by the worker or by the hook.
- A completion is `REP_EVENT_COMPLETED` with `F_GUARANTEED | F_TERMINAL`,
  the final status, the service revision and up to 24 bytes of service payload.
  Delivery moves the operation to RETIRED: its record is free again and the
  handle stays open for reading results until it is closed.
- Closing the handle of an unfinished operation, or stopping the instance,
  DETACHES it: its record is released, nothing is delivered, and the slot stays
  occupied (bounding the next instance's quota) until the worker finishes.
  A detached operation keeps whether cancellation was requested before: if
  not, `op_begin` admits it once (`REP_OK` with `detached` true) and
  `should_stop` stays false, so work accepted before STOP is completed; if
  so, `op_begin` answers `REP_ERR_CANCELLED` and `should_stop` true. `finish`
  frees its slot and answers `REP_ERR_STOPPING`, so the worker frees the
  results. A service may skip work whose only product is a result for the
  application (storage reads).
- `roundie_elf_op_submit_detached` admits an operation without a handle or a
  TERMINAL record, only from the instance's own `on_stop` or `on_destroy`
  (state STOPPING or UNLOADING, core phase STOPPING), within the same 32
  slots. It is how a service accepts work submitted during teardown (§8.3);
  `status.detached_submitted` counts them.
- Inputs are copied at submission, so a worker never reads application memory
  and operations never delay unload.
- Decision (reversible, recorded here): the table is shared by all
  instances rather than per instance, because DETACHED operations must outlive
  theirs; the handle table and the 32 records bound the live ones.

### 8.3 Lifecycle behaviour (SPECIFIED)

| Class | SUSPENDED | STOPPING | After UNLOADED |
|---|---|---|---|
| State read | allowed | allowed | — |
| Subscription | PAUSED | CLOSED at step 3 | — |
| Session | per service (§12); revoked ones keep a tombstone | CLOSED at step 3–5 | — |
| Operation | runs; completion held | READY → RETIRED; running → DETACHED | detached ones may finish |
| Lease | REVOKED(`SUSPENDED`) | CLOSED | — |
| Timers | paused; a periodic timer restarts its phase on resume and never accumulates ticks; a one-shot that came due fires once after resume with `F_GAP` | cancelled | — |

**Resume (user decision, 2026-12-08).** After RESUME the application can
reacquire every resource lost during SUSPEND: the same `service_get`, `open`,
`subscribe`, `lease` and `timer_start` calls succeed as at start, subject only
to the same arbitration, permission and quota as any other request. Nothing
the system revoked at suspend stays reserved against the instance.

SUSPEND has no production trigger today (V10). The contract above is what a
future trigger (for example a system overlay) must provide; until one exists,
the launcher unloads applications and PENDING device tests for suspend are not
required for the freeze.

**Suspend stays (user decision, 2026-12-10, D4).** SUSPEND and RESUME remain
in the contract. Their first production trigger is still to be found
(candidates: a system overlay, an alarm, an incoming notification); until it
exists the system may stop an application instead of suspending it, and an
application must not depend on being suspended rather than stopped.

**Descriptor callbacks (user decision, 2026-12-10, D7; IMPLEMENTED
2026-12-17).** `start` and `on_event` are required. `init`, `suspend`,
`resume`, `stop` and `destroy` are optional: NULL means the application has
nothing to do at that step; the system skips the call and continues as if it
returned 0. A non-NULL callback must lie in the loaded image, as before; the
loader refuses the ELF otherwise (`application-callback`). The teardown
order of §8.4 is unchanged: the system still closes the instance's handles
and resources when `stop` or `destroy` is NULL.

**Calls in `on_stop` and `on_destroy`.** Allowed: state reads, blob read and
write (as today, `manager.c:486, 849`), closing or releasing the instance's
own handles, leases and memory, `log`, and private-file write and remove
submissions whose data is copied at submission (§10.1); those run DETACHED
after the instance ends, bounded by the operation table and the service's
queue (a full queue answers `REP_ERR_BUSY`), and their result is not
delivered: the call returns `REP_OK` with the operation handle 0. Refused with
`REP_ERR_STOPPING`: new sessions, subscriptions, leases, timers, reads and UI
changes.

**Work accepted before STOP (IMPLEMENTED, 2026-12-09).** An operation the
application submitted before STOP and did not cancel is not dropped at STOP:
it becomes DETACHED and still runs (§8.2.1). Only cancellation requested
before STOP, or a service that has nothing left to deliver (a read), ends it
without effect.

**Ownership, durability, races (IMPLEMENTED, 2026-12-09).**
- The system owns everything a detached operation needs (its copied name,
  data and directory) from the call on; it never refers to application memory,
  so it neither delays UNLOAD nor needs a hold (step 6), and it reaches no
  callback of an ended instance (no record, no handle).
- Durability: a detached write is durable only once the worker completes it.
  A reset, power loss or fault before that leaves the old file (temporary
  file, fsync, rename; §12.12); its result, including a failure (quota,
  I/O), is logged (`storage4: Detached write <dir>/<name>: <status>`),
  whether it was detached before it began or while it ran, and not reported.
- Closing the handle of an unfinished write is no longer "never mind": the
  write still runs. An application that wants it not to happen cancels it
  first.
- Restart, OTA, USB storage mode, sleep and the recovery restarts wait while
  any storage job is pending (except the deferred Safe Mode restart, which
  waits at most 3 s, against at most 4 jobs): `roundie_app_runtime_busy()` includes
  `roundie_elf_storage4_pending()` (busy reason `storage`). A relaunch is not
  delayed: the storage queue is FIFO across instances, so the next instance's
  first read sees the previous instance's detached writes.
- Package update and removal do not touch `/storage/app-data/<id>`, so a
  detached write that lands after them is the same as one before. (Removal
  leaving app-data behind is pre-existing behaviour, not decided here.)

### 8.4 Teardown order (SPECIFIED)

1. **LP1:** STOPPING; admission closed under the runtime lock. New resource
   calls return `REP_ERR_STOPPING`; releases succeed (idempotent).
2. A callback that is already running finishes (teardown runs on the executor
   between callbacks, V9).
3. Invalidate all handles of the instance (generations advanced, tombstones
   written); detach subscriptions; end leases; clear the event FIFO; retire
   READY completions.
4. Request cancellation of sessions and operations; hardware paths stop feeding
   application-visible buffers. Steps 3–4 for each service run in its
   `on_stop` hook, service by service in the order the services were added
   at boot; `on_suspend` and `on_resume` follow the same order (EABI-F D1,
   `roundie_elf_service_ops_t` in `manager_private.h`; IMPLEMENTED
   2026-12-17).
5. Call `on_stop` (bounded by the callback budget). Releases return `REP_OK`;
   storage writes may be submitted (§8.3).
6. Wait up to `T_ack` for session and GUI acknowledgements. Operations do not
   delay unload: they are DETACHED and own their buffers (§10).
   If an owner that may still read application-visible memory has not
   acknowledged, the instance enters **UNLOAD_BLOCKED**: the ELF and its
   memory stay quarantined, launching and package writes are refused, a
   diagnostic is recorded, and a restart is scheduled when Flash is idle.
   Memory is never freed on a timeout.
7. Call `on_destroy`.
8. Retire the UI tree in the GUI; free system memory lent to the application
   (frames, §10.3).
9. Free SDK allocations.
10. **LP2:** unload the ELF.

Today's order differs (V9: timer detach before `on_stop`, UI wait without bound,
audio proceeding after 200 ms). §17 lists aligning it.

Implementation of step 6 (verified on host only): an owner that may still
read application-visible memory calls `roundie_elf_hold_acquire(instance)`
(refused once the instance is stopping) and `roundie_elf_hold_release`, from
any task. Unload waits for the holds before `on_destroy` for up to
`CONFIG_ROUNDIE_REP4_ACK_TIMEOUT_US` (placeholder 200 ms, to be measured, F8),
without blocking the executor; it then enters `ROUNDIE_ELF_UNLOAD_BLOCKED`:
`on_destroy` is not called, the ELF image, SDK blocks and submitted input stay
allocated, `roundie_elf_prepare` refuses new launches, the instance id cannot
acquire new holds, and `status.unload_blocked` counts the event. A late
release completes the unload. Scheduling a restart from UNLOAD_BLOCKED is not
wired yet (PENDING: needs the main integration and a Flash-idle signal).

Assessment of the hold (review 2026-12-09). No production component acquires
a hold: storage copies its input and needs none, and so will every service
that follows §10.1. The holders step 6 is written for are owners that read
memory the application can still change: the GUI drawing from application
buffers and zero-copy audio or display paths (§10.2, §10.3). The mechanism is
kept because it is small, host-tested and measured on the 1.85B through
`RE1 HOLD`, and removing it would leave those designs without the bound
§8.4 requires. It is not extended (no restart scheduling) until a real holder
exists. Before the freeze: if no service of the first hardware stage needs a
hold, remove it, or record why it stays.

**Decision (user, 2026-12-10, X2).** The hold and `T_ack` stay until `draw`
and `input` are designed and tested (E6), whose lent buffers are the expected
first holders. If E6 needs no hold, it is removed before the ABI 4 freeze.

**Decision (user, 2026-12-29, X2 closed).** The hold and `T_ack` stay, without
extension. `draw` is the first production holder: the launcher holds a
submitted frame while it copies it, and unload waits for the release. `input`
needs no hold (it copies). Restart scheduling from `UNLOAD_BLOCKED` is not
added until something needs it. The hold is internal, not part of the public
ABI.

### 8.5 Faults (SPECIFIED, from V8)

- An exception or stack-guard fault in application code restarts the device; a
  crash record names the application. There is no in-place recovery, and none
  is promised: native code may have corrupted system memory.
- A callback that does not return restarts the device through the task
  watchdog. Unloading code that may be on the stack is forbidden.
- EXIT during a long callback waits for the callback; the watchdog bounds the
  wait. **PENDING:** a shorter executor deadline (method: separate watchdog user
  for the executor with a 2 s limit; criterion: EXIT on a looping application
  ends in a crash record and restart within 3 s, no false trigger in the E0
  stopwatch scenarios).
- `on_stop` and `on_destroy` never run after a fault: every fault restarts
  the device, so no application code runs again in that boot, and data the
  application had not yet handed to a service is lost. A failed `start` or a
  refused policy is a result, not a fault: `on_stop` then cleans up the
  partial start (`callback-start-or-policy`, docs/app-lifecycle.md). Checked
  on the 1.85B by the fault runner (faults 2–4: no `DIAG stop`; fault 5: it
  runs).
- System state that must survive a fault (deadlines, §12.11) is kept outside
  the instance (RTC no-init memory with CRC or NVS).
- **Architectural decision (2026-12-09, by the project owner):** a fault the
  crash record attributes to the application (origin `app_code`,
  `app_callback` or `app_stack_overflow`) after a panic or watchdog reset
  does not enter Safe Mode. The device starts normally and that image (id and
  ELF digest) is blocked: its launches are refused (`launch-blocked-package`)
  until a new version is installed, the package is removed or the user
  unblocks it (RP1 `UNBLOCK`). Only this reset's own crash record with the
  launched image's digest attributes a fault; the third attributed fault with
  no session ending in between enters Safe Mode (`core`). Every other
  abnormal reset after the stable stage still enters Safe Mode (`core`).
  Details and the fallbacks: [safe-mode.md](safe-mode.md), "Application
  faults". The desktop has no BootGuard and blocks nothing.

## 9. Events and backpressure

### 9.1 Event record (SPECIFIED; layout VERIFIED on 8 targets, §16)

```c
typedef struct {
    uint16_t service;        /* REP_SVC_* */
    uint16_t kind;           /* 0x0001..0x00FF common, 0x0100.. per service */
    uint32_t flags;          /* REP_EVENT_F_* */
    rep_handle_t handle;     /* 0 if none */
    uint32_t revision;       /* source revision */
    uint32_t correlation;    /* operation or gesture id */
    uint32_t payload_length; /* 0..24 */
    uint64_t monotonic_us;   /* when the reported state held */
    int32_t status;          /* final status or reason */
    uint32_t dropped;        /* reserved, 0: no stream FIFO (X1) */
    uint8_t data[24];        /* per-kind data struct */
} rep_event_v4_t;            /* 64 B */
```

Common kinds: `COMPLETED`; `SERVICE_STATE`, `AVAILABLE`, `REVOKED` and
`EXPIRED` are reserved. The event pointer is valid only during `on_event`.

**One terminal-event rule (user decision 2026-12-10, D3; recorded
2026-12-17).** Every handle that ends (an operation, a session, a lease)
ends with exactly one `COMPLETED` event carrying `F_GUARANTEED` and
`F_TERMINAL`; `status` holds the final status (`REP_OK` for a normal end, a
negative `REP_ERR_*` otherwise) and, for sessions and leases, the payload
defined by the service carries a `uint16_t reason` (`rep_power_lease_end_t`,
`rep_audio_out_end_t`, `rep_audio_in_end_t`); an operation's payload is its
result. Expiry, revocation, preemption,
permission loss and draining are reasons, not kinds. The kinds
`SERVICE_STATE` (1), `AVAILABLE` (2), `REVOKED` (3) and `EXPIRED` (5) are
reserved: no major-1 service produces them, and a later minor may define
them only as new, additional notices (§3.4), never in place of `COMPLETED`.
Applications ignore unknown kinds as before. State changes of a service are
read with `service_info`.

### 9.2 Delivery classes (SPECIFIED)

| Class | Storage | Guarantee while RUNNING | Overflow |
|---|---|---|---|
| **Lifecycle** | runtime control path | always delivered as callbacks | cannot overflow |
| **Terminal notices** (session and lease `COMPLETED`, §9.1) | terminal record reserved at admission | exactly once | cannot overflow: one record per handle |
| **Completions** | terminal record reserved at admission | exactly once | cannot overflow: bounded by `max_operations` |
| **State** (battery, display state, time change, service state, timer ticks) | state record per source | latest value, `F_COALESCED` | cannot overflow: one per source |
**Stream FIFO removed (X1; user decision 2026-12-29).** ABI 4 has no stream
class. Input moves, motion and audio levels are state records: the latest
value, loss shown by `F_COALESCED`, `sequence` and gaps. E6 gave the FIFO no
user (`input` 1.0 delivers MOVE as the current position, the user's choice
of 2026-12-29), so the dispatcher no longer has one. `limits.event_queue_capacity`
is 0, `REP_EVENT_F_DROPPED` is never set and `dropped` is 0; the fields stay
reserved in the 64-byte event for a later minor that may define a stream
class as an additional mechanism.

Input `DOWN`/`UP`/`CANCEL` are terminal-or-state records of a gesture table, so
a gesture always ends with `UP` or `CANCEL` (roadmap E2).

Terminal and state records together are bounded by `max_operations`.

**Suspend and resume.** At suspend, delivery pauses; nothing is discarded.
Terminal and state records keep what they hold, and state records keep
coalescing. At resume, every record still pending carries `F_GAP`. At stop the
dispatcher forgets every record.

Implementation: `components/roundie_elf/rep4_events.c` (pure, under the
runtime lock), verified by T8 on host (§16) and wired into the runtime (F5).

### 9.3 Order (SPECIFIED)

Each produced event gets a sequence number. The dispatcher delivers pending
items in sequence order across all classes; a coalesced item takes the number
of its newest update. Consequences:

- for one handle, events arrive in production order, and the terminal notice is
  the last event for that handle (pending stream events of a handle are purged
  when it becomes terminal);
- a revocation's terminal `COMPLETED` is produced after the revocation's LP,
  so a call made while processing any earlier event already gets
  `REP_ERR_UNAVAILABLE`;
- a coalesced state event is delivered at the position of its newest update
  and reflects the state then; to keep a source that updates faster than the
  executor delivers from starving (every update would move it behind the
  others), a state record that waited `REP4_EVENT_STATE_MAX_WAIT` (8,
  EXPERIMENTAL) deliveries is delivered next, oldest wait first; after such a
  delivery the next one follows sequence order, so aged records take at most
  every second delivery and never hold back completions or terminal
  notices (with more than about 8 sources updating faster than the
  executor, a state record may then wait longer than the bound) (verified on
  host by `test_state_starvation_bounded`, on desktop by the diagnostic flood,
  see `docs/rep4-diag.md`); completions and terminal notices carry the
  service `revision` at their LP, which is the only reliable way to order them
  against state. (Today's FIFO merge keeps the *older* position,
  `manager.c:893-924`, which can show a newer state before an older failure.)
- lifecycle callbacks are not reordered with events: events produced before a
  lifecycle transition are delivered (or retired) according to §8.3 before the
  transition's callback.

### 9.4 Producers and a stalled application (SPECIFIED)

- Posting never blocks and never allocates; a state record coalesces instead
  of queueing. Posting wakes the executor, which
  delivers up to a measured number of events per wake. Sources faster than
  the measured rate are offered only as `read_batch` rings.
- Implementation (IMPLEMENTED; verified on host only). Producers on any task
  call `roundie_elf_wake()` after a post, a completion (`op_finish` returning
  `REP_OK`), the last hold release, a control request or a shutdown; on the
  board it gives a binary semaphore, on the desktop it kicks the executor.
  For ABI 4, one step delivers events back to back until none is ready, a
  control request or shutdown is pending (it is serviced next), the instance
  left RUNNING, or `CONFIG_ROUNDIE_REP4_BATCH_US` (placeholder 4 ms) elapsed.
  A batch cut by its budget makes the executor sleep one tick
  (`vTaskDelay(1)`), so a steady stream cannot starve the tasks below it
  (io_worker at priority 1, idle); otherwise it sleeps on the semaphore until
  the next armed timer, at most one tick. ABI 2 and 3 still deliver one event
  per step but are woken by posts too.
- Throughput analysis (hypothesis until measured, F8). Before: one event per
  10 ms poll, at most about 100 events/s, and a post waited up to 10 ms.
  Now, with `CONFIG_FREERTOS_HZ=100` (verified in the built sdkconfig) and a
  callback costing c µs, a saturated executor delivers about 4000/c events per
  4 ms batch plus up to 10 ms of yield, using at most about 30 % of its core;
  for c = 50 µs that is about 80 events per 14 ms. A post reaches an idle
  executor without the poll delay. Expected load: IMU 100-400 Hz, touch about
  60-120 Hz, audio frames about 50 Hz and storage completions; all fit, and
  a callback that blocks the executor only coalesces state records
  (`F_COALESCED`); nothing queues behind it.
  Pending experiment: on both boards, measure post-to-callback latency, events
  per second at c = 10, 50 and 500 µs, the GUI frame gap and io_worker
  progress under a saturating stream; accept when the GUI gap stays at or
  below 33 ms and io_worker is never starved for more than one batch.
- Admission of an operation, session or gesture reserves its terminal record;
  if it cannot, the call fails with `REP_ERR_LIMIT` and produces no event.
  Every event has a reserved record, so admitted operations can never
  starve input or timers. (Today one 8-slot FIFO holds everything and drops the
  newest event when full, `manager.c:929-933`; suspend and stop empty it,
  `manager.c:783, 1030`.)
- No system task waits for an application to consume an event.
- An application cannot refuse delivery; the only way to stop consuming is a
  callback that does not return, which ends in a restart (§8.5).
- Nothing is delivered after STOPPING except `on_stop` and `on_destroy`.
- One application runs at a time (REP §1.4), so there is no inter-application
  starvation; the executor yields between callbacks, and its priority below the
  GUI is a measured choice (roadmap P1, commit `61cfddc`).

### 9.5 Limits (SPECIFIED; values PENDING)

`core.limits()` reports `event_queue_capacity`, `max_operations`,
`max_handles`, `callback_budget_us`, `timer_min_period_us`, `timer_quota`,
`heap_quota_bytes`, `alloc_alignment`, `frame_quota_bytes`. Service descriptors report their own
quotas. The values are set from E0-style measurements per device and may
change between firmware versions; applications read them, never hard-code them.
Until F8 the firmware takes the configurable ones from Kconfig
(`ROUNDIE_REP4_*`, menu "ABI 4 runtime limits"); those defaults are
placeholders, not platform limits. `max_operations` and `max_handles` are the
sizes of the core's static tables; `event_queue_capacity` is 0 (no stream
FIFO, X1).

## 10. Buffers and memory

### 10.1 Rules (SPECIFIED)

There are three buffer classes; every pointer parameter of a service
function belongs to exactly one, and its header comment names it:

| Class | Who owns it | Valid while | May be on the callback stack |
|---|---|---|---|
| borrowed | application | the call | yes |
| submitted | application, copied by the system at `submit` | the `submit` call | yes |
| lent | system, allocated for the instance | the instance (until teardown step 8) | no (system memory) |

A synchronous call uses only borrowed buffers. An asynchronous operation
never holds an application pointer: its input is a submitted buffer, copied
before `submit` returns, and its result is read into a borrowed buffer by a
later call (`op_read`-style) after the TERMINAL event. So the application can
free or reuse its buffers as soon as any call returns, and no system worker
ever needs the application's memory to stay valid (rule 2).

1. **Borrowed for the call.** Application pointers passed to a function are
   read or written only during the call, on the executor. The system copies.
   This is the default for every service.
2. **No foreign access.** No system worker, the GUI task, an ISR or a DMA
   engine ever reads or writes application memory (the ELF image or SDK
   allocations). (Today true by construction, V7.)
3. **Copy-in at submission, copy-out after completion.** Operations copy their
   input into system buffers at `submit`; results stay in system buffers until
   the application copies them with a read call in a later callback. A DETACHED
   operation frees its own buffers.
4. **Lent system buffers.** Where zero-copy pays (canvas frames), the system
   lends memory it allocated for the instance. The application writes it
   between `acquire` and `submit`. Its lifetime is the instance: revocation,
   suspend or preemption change the handle state only; the memory is freed at
   teardown step 8, after the last application code has run. A write into a
   revoked frame is harmless.
5. **Instance memory accounting.** Lent buffers count against an instance
   quota. Draw frames have their own, `frame_quota_bytes` (user decision
   2026-12-29), because a frame is about 60 times the core heap quota; other
   lent buffers count against `heap_quota_bytes`.

### 10.2 DMA, cache, placement (SPECIFIED)

Applications never see DMA capability, cache lines or memory regions. The
system places lent buffers where the consumer needs them (internal SRAM or
PSRAM), aligns them, and performs cache write-back or invalidation at
`submit`/`acquire`. Descriptors report only `buffer_alignment` and sizes.
Whether a lent buffer is consumed in place or copied into a DMA band is the
system's choice (PENDING per service: E6 for frames).

### 10.3 Per service

| Service | Model |
|---|---|
| `audio_out` | copy into the system ring (`write`), as v3 |
| `audio_in` | copy out of the system ring (`read`) |
| `storage` files | copy-in on write submission, copy-out after read completion; per-operation size limit in the descriptor (I/O is chunked at 4 KiB by `io_worker`, roadmap EABI) |
| `http` | request copied at submission; response body read in chunks after completion |
| `draw` | lent frames (rule 4); package resources are system-owned and referenced by handle |
| `media` | no application buffers |
| `motion` | `read_latest` copies one sample; `read_batch` (copy from a system ring) not in minor 0 |

## 11. Power leases (IMPLEMENTED in `power` 1.1 for keep-on and brightness; thresholds PENDING)

### 11.1 Kinds

| Kind | Effect | Feature bit |
|---|---|---|
| `KEEP_SCREEN_ON` | postpones the automatic screen timeout | on when PowerManager has DISPLAY_AWAKE leases (stage of `power` v1) |
| `BRIGHTNESS(percent)` | requests a level within the descriptor's `[min, cap]` | on with brightness control |
| `SLEEP_INHIBIT` | blocks **automatic** light sleep while held | **off** until automatic sleep exists (today sleep is explicit only, V11) |

System operations (storage, HTTP, media) hold system-owned inhibitors for their
own duration; applications never lease for them.

### 11.2 Rules

- One lease per kind per instance; foreground only.
- Every lease has a grant period (proposed 120 s) and an absolute cap of
  continuous holding without user input (proposed 10 min, the existing
  inhibitor maximum). `renew` restarts the period within the cap; touch or BOOT
  resets the cap.
- Expiry is normal: `EXPIRED` to the application; it is not counted as a leak.
- Precedence: **user action > critical battery > system policy (OTA, USB
  storage, Safe Mode, recovery) > application**.
  - A user screen-off, the power menu, or a user brightness change revokes the
    matching lease for the rest of the instance (`REVOKED(USER)`).
  - Explicit sleep from the menu ends the application as today (V11).
- Aggregation: keep-on and sleep-inhibit are OR-ed with system inhibitors;
  brightness = min(application request, battery cap), unless the user changed
  brightness during the instance.
- Low battery and charging: no policy exists today (V12). Proposed: at LOW
  revoke keep-on and sleep-inhibit unless charging, cap brightness; at
  CRITICAL revoke all. **PENDING:** thresholds from E0 current measurements
  and gauge accuracy on both boards.
- SUSPEND and STOP end leases (§8.2).
- Implementation needs an application owner kind in PowerManager inhibitors
  and a renewal call (V12); `release_owner` exists.

### 11.3 Implementation (`power` minor 1, 2026-12-09)

Decision: leases are core operations (§8.2.1) owned by the power service, not
PowerManager inhibitors. The handle is the lease; `handle_close` releases it
without an event; any other end is one guaranteed terminal `COMPLETED` with
`rep_power_lease_end_t{kind, reason}` (status `TIMEOUT` for expiry,
`UNAVAILABLE` for a revocation). At STOP the handle is closed with the others
and the system frees the lease. This reuses the core's ownership, generation
and reclaim checks, so no new ABI 4 foundation mechanism was needed.

- Logic (`power4_lease.c`, host-testable): one slot per kind, the instance,
  grant 120 s, cap 10 min since the last user input, admission (`DENIED`
  after a user revocation of the kind, `UNAVAILABLE` on CRITICAL and for
  keep-on on LOW without charging, `BUSY` for a second lease of a kind) and
  the effect (keep-on; brightness = request, held at most at the user's level
  on LOW).
- Who ends a lease:
  - the GUI task's power poll (`power_gui.c`, every iteration): expiry,
    battery, a user brightness change, leases the application released;
  - the user's screen-off (menu, RW1 `SCREEN OFF`): keep-on, `USER`;
  - the manager: SUSPEND (`SUSPENDED`) and STOP.
- `acquire_lease` and `renew_lease` check the caller first (a foreign
  instance gets `INVALID`, a stopping one `STOPPING`), then free leases the
  application already closed, so a renewal of a closed handle is `STALE` and
  a new acquisition is not `BUSY` until the next poll.
- The effect is applied only by the GUI task, which owns the backlight; it
  reports the applied state to `display` (§12.3). The user's brightness is
  never changed by a lease.
- Values (grant, cap, LOW and CRITICAL thresholds) are placeholders until E0
  measures current draw; `SLEEP_INHIBIT` is not offered (no automatic sleep).

## 12. Service catalog

IDs are permanent (§0.2). Each service below lists: contract, access class,
lifecycle exceptions, features, and review notes. Major 1 of each is the
first public contract; services marked "later" get their header in their
roadmap stage, following this text, and report `ABSENT` until then.

| ID | Service | Classes | Suspend | Stage |
|---|---|---|---|---|
| 0x01 | `core` | calls, timers | timers paused | EABI |
| 0x02 | `ui` | session (view), events | view hidden | EABI; E2 |
| 0x03 | `display` | state read, subscription | — | EABI |
| 0x04 | `input` | subscription (gesture records) | paused | E2 |
| 0x05 | `draw` | session (canvas), lent frames, operation | frames refused (`BUSY`) | E6 |
| 0x06 | `audio_out` | session | revoked | EABI; E4c |
| 0x07 | `audio_in` | session | revoked | E4d; implemented 1.85B (§12.8) |
| 0x08 | `motion` | subscription | paused | E5 |
| 0x09 | `power` | state read, subscription, lease | leases revoked | EABI (state); leases later |
| 0x0A | `time` | state read, subscription | paused | EABI |
| 0x0B | `deadline` | system-owned records | unaffected | E4a/b |
| 0x0C | `storage` | calls (blob), operations (files) | operations run | EABI |
| 0x0D | `settings` | state read, subscription | paused | E3 |
| 0x0E | `random` | calls | — | E1 |
| 0x0F | `network` | state read, subscription, lease (connectivity) | lease revoked | E7a |
| 0x10 | `http` | operations | operations run | E7c |
| 0x11 | `media` | session | revoked | E8 |

IDs 0x12–0xFFFF are unassigned. Hardware neither board has (vibration motor,
heart rate, GNSS, rotary input, application buttons) gets an ID when a device
offers it; that is an additive change (§3.4). The expansion connector, UART,
GPIO, USB, OTA, BootGuard and partitions are not offered to applications.

### 12.1 `core`

`service_info`, `service_get`, `limits`, `system_info` (firmware version, ABI,
locale, 24-hour and unit preferences; no board identity), `log`,
`monotonic_us`, `alloc` (alignment ≥ `alloc_alignment`), `release`,
`timer_start(period_us, flags)` (periodic or one-shot, minimum and quota from
`limits`), `handle_close`, `handle_status`, `timer_set(timer, period_us,
flags)` (re-arm, change or disarm a timer without a new handle). Header:
[`include/rep/rep4.h`](../include/rep/rep4.h).

`log` copies the line into a ring of 32 lines and returns; `io_worker`
writes it to the console later, so the line's console time stamp is the time
of output, and a line the application wrote just before a crash may be lost.
A full ring drops the line, and the next line written reports how many were
dropped. Before this, `log` wrote to the console in the call; on the 1.85B
each line waited about 10 ms for UART0 at 115200 baud, and a callback that
logged 25 lines took 240 ms (measured 2026-12-09, `docs/rep4-diag.md`).

Review note: the v3 timer floor (50 ms, one timer) is too slow for a game
loop; frame pacing comes from `draw` (`FRAME_DONE`), and timer limits are
runtime values.

Implementation decisions (`components/roundie_elf/rep4_core.c`, wired in
`manager.c`; host-verified, not yet measured on a board):

- A timer is a handle of type TIMER with one reserved STATE record (§9.1).
  `REP_CORE_EVENT_TIMER` carries `expirations`, the ticks posted and not yet
  delivered; a late executor counts the periods that passed and never
  replays them as a burst.
- A fired one-shot timer stays OPEN and idle until the application closes
  it, so `handle_status` stays meaningful and the close is idempotent.
- At SUSPEND timers pause. At RESUME a periodic timer restarts its phase
  (no catch-up for the suspended time); a one-shot that came due while
  suspended fires once with `REP_EVENT_F_GAP`; a one-shot not yet due keeps
  its absolute deadline. Timers may be started again in `on_resume`.
- At STOP (§8.4 steps 1 and 3) every handle of the instance is closed with
  `REP_ERR_STOPPING` and the event queue is cleared before `on_stop` runs; in
  `on_stop`, `timer_start` and `alloc` return `REP_ERR_STOPPING`, while
  `handle_status`, `handle_close` and `release` still work.
- `timer_set` re-arms a timer from now: a fired one-shot can fire again
  with the same handle, a periodic timer restarts its phase, and period 0
  disarms it (the handle stays OPEN and counts against `timer_quota`). An
  undelivered tick of the previous arming is discarded. Errors leave the
  timer unchanged: `REP_ERR_STALE` for a closed or foreign handle,
  `REP_ERR_INVALID` for unknown flags or a nonzero period below the minimum,
  `REP_ERR_STOPPING` from LP1 on.
- Pointer arguments (§4.4) must be 4-byte aligned and inside the loaded
  image, an SDK allocation of the instance, or the calling callback's stack.
  Output pointers must be writable: the image's writable sections, an SDK
  allocation or the stack. Inputs (log text, storage names and write data)
  may also be in read-only data. Log text and storage names are exempt from
  the alignment rule.
- Runtime limits come from Kconfig (`ROUNDIE_REP4_TIMER_QUOTA` 4,
  `..._TIMER_MIN_PERIOD_US` 50000, `..._HEAP_QUOTA_BYTES` 4096,
  `..._CALLBACK_BUDGET_US` 100000; alignment 4). The core clamps the timer
  quota to its 16 static slots. `alloc` has no block-count limit: each
  block is charged its size plus 16 bytes of bookkeeping against
  `heap_quota_bytes`, and blocks not released are freed at unload. All values
  are placeholders until F8 measures them.
- `system_info` reports `flags` 0 and locale `en`: there is no preference
  source yet. The desktop build sets no firmware version.
- The firmware implements only `core` 1.0 for ABI 4 so far. A manifest that
  REQUIRES any other service fails the launch with
  `manifest-unsupported:0xNN`; an optional (USE) declaration does not.

### 12.2 `ui`

The v3 widget set and round widgets rebased on ABI 4 status codes, plus the
E2 ring and widget gestures, and a `CANVAS` widget type used by `draw`. The UI
tree is owned by the GUI task; requests are accepted asynchronously (a handle
is acceptance, not existence, REP §12.4). `ui_update` coalesces per widget and
property (recorded decision, roadmap P2); non-coalescible requests return
`REP_ERR_BUSY` when the command queue is full.

**Implementation, ui 1.0 widgets (ABI 4 ui, 2026-12-29;
`include/rep/rep4_ui.h`, `components/roundie_elf/ui4.c`, `ui4_state.c`).**
EXPERIMENTAL until the ABI 4 freeze; the contract choices below are
recorded here for confirmation, not frozen.

- Features `WIDGETS | ROUND | CANVAS`. The service reuses the ABI 3 widget bridge
  (`components/roundie_app_ui`): the instance is the bridge generation, the
  GUI task realises the widgets, and ABI 4 adds no second widget tree.
- `view_open(instance, 0, &view)`: one view per application; the view is a
  subscription handle and the input events arrive on it. A second view is
  `REP_ERR_BUSY`. The view is shown when its creation command is applied.
  `handle_close(view)` removes the view and its widgets without blocking the
  callback; the bridge finishes at the next `ui` call or at stop.
- A `draw` canvas attached with widget 0 is the whole view: it and a `ui`
  view exclude each other (`REP_ERR_BUSY` either way). A canvas attached to a
  `CANVAS` widget shares the view.
- `CANVAS` (2026-12-29): a rectangle of the view (x, y, width, height inside
  360 × 360; no text or values; options `HIDDEN` at most; one per view, a
  second is `REP_ERR_INVALID`). The bridge accepts it only from ABI 4 `ui`
  (`roundie_ui_create_canvas()`), never from ABI 3 `create`. The GUI task
  realises it as an `lv_canvas` with a width × height × 2 B RGB565 buffer in
  PSRAM (black until the first frame), freed when the view is destroyed. It
  takes no input in 1.0. `draw`'s `canvas_attach(widget)` draws into it
  (§12.5).
- `create(instance, view, &spec, &widget)` with `rep_ui_spec_t`
  (LABEL, BUTTON, LIST, ARC_SLIDER, EDGE_BUTTON, DIALOG, CLOCK_HANDS, CANVAS); at most
  `REP_UI_VIEW_WIDGETS` (7) widgets, then `REP_ERR_LIMIT`. Widget ids are the
  bridge's (32-bit, never reused while the firmware runs), not core handles;
  there is no per-widget destroy in 1.0.
- `set` (VISIBLE, ENABLED, VALUE, COLOR; widget 0 is the view, COLOR only),
  `set_text` (UTF-8, at most 95 bytes), `widget_state` (committed, requested,
  pending, activations). A full bridge queue (12 commands) is
  `REP_ERR_BUSY`; a request the bridge refuses is `REP_ERR_INVALID`; a
  widget that is not the caller's is `REP_ERR_STALE`.
- Input: `REP_UI_EVENT_INPUT` (ACTIVATED for buttons, VALUE for sliders and
  lists) is a state record and coalesces; each widget's `activations` counter
  rises with every activation, so coalescing loses no count.
- Lifecycle: suspend hides the view, resume shows it, stop closes admission
  and destroys the view before the ELF is unloaded.

**Measured (1.85B, firmware 0.3.228-ui, `rep4_ui` diagnostic, 2026-12-29;
injected input through the bridge diagnostics, not touch):** 52 checks pass,
0 fail; 3 injected button activations and 1 edge-button activation counted,
slider and list values committed (60, 2); input-to-delivery latency at most
210 µs; callback maximum 923 µs; internal heap 112647 bytes before and after,
UI bridge empty after unload (no widgets, no outstanding objects).
**Measured, CANVAS (1.85B, firmware 0.3.230-canvas, `rep4_ui` diagnostic
with `ui` and `draw` together, 2026-12-29):** 4555 checks pass, 0 fail
(`trace-archive/e6/canvas/smoke-run2.out`, not committed); a 140 × 64
`CANVAS` widget, `canvas_attach` to it (to a button `REP_ERR_INVALID`, to an
unknown id `REP_ERR_STALE`, widget 0 with the view open `REP_ERR_BUSY`),
frames of the widget's size, a dirty rectangle wider than the widget
`REP_ERR_INVALID`; 4495 FRAME_DONE events in about 10 s, each frame drawn
after the previous one's FRAME_DONE, none `REP_ERR_BUSY`; callback maximum
16.5 ms (the attach callback, which allocates and zeroes the two 259 200 B
frames, as in the `draw` smokes); internal heap unchanged during the run;
bridge empty after unload. Run 1 failed one diagnostic check (a second
`CANVAS` created as the seventh widget met `REP_ERR_LIMIT` first): the
diagnostic now creates `CANVAS` sixth.
Rerun on 0.3.232-audio (2026-12-29, after frames are zeroed by their first
acquire instead of by attach; `trace-archive/e5b2/fix232/`): 4730 checks
pass, 0 fail, 4670 frames, callback maximum 8.8 ms (was 16.5 ms), latency
maximum 229 µs, PSRAM back to the pre-launch level after unload.
**PENDING:** real touch, a visual check (the frames' pixels on the panel),
suspend/resume with a view, the 1.75C board, input on a `CANVAS` widget.

**Decision (user, 2026-12-29).** In `ui` 1.0 removing the whole view is
enough; single widgets are not removed.

### 12.3 `display`

`describe`: logical size, shape, visible radius, safe inset, baseline pixel
format (`RGB565`, mandatory on every device), additional formats, `EMISSIVE`
hint. `state`: `ON`, `DIMMED`, `OFF`, with change events. Applications keep
running while the screen is off (V11 context) and should lower their rates.
Brightness and keep-on are `power` leases, not `display` calls (one lease
mechanism).

**Status: display 1.0 IMPLEMENTED** (EXPERIMENTAL; `include/rep/rep4_display.h`,
`components/roundie_elf/display4.c`, `display4_state.c`).

- `describe(out)`: logical width and height, shape (`ROUND`), visible
  radius, the inset of the largest centred square inside the circle, formats
  (`RGB565`) and flags (`EMISSIVE` from the board capability
  `ROUNDIE_BOARD_CAP_EMISSIVE_DISPLAY`: 1.75C AMOLED yes, 1.85B LCD no). The
  application never learns the panel, its controller or its native
  resolution: 1.75C reports the logical 360 × 360 it is scaled to.
- `state(out)`: `ON`/`OFF`, the applied brightness, flags `KEPT_ON` and
  `LEASED_BRIGHTNESS` (a lease is in effect), and the time of the last
  change. `REP_ERR_UNAVAILABLE` before the GUI reported a first state.
  `DIMMED` is defined but not reported: the power policy has no dim step.
- `subscribe(REP_DISPLAY_TOPIC_STATE)`: the core subscription mechanism
  (§12.10): the current state at once, then each change, coalesced, `GAP`
  after a suspension.
- Source (decision): the GUI task reports the state it applied to the panel
  (`roundie_elf_display4_set`) at the end of each power poll; an event is
  posted only on a change. No new task, timer or panel access. Lock order:
  the display lock, then the runtime lock.
- Features: `STATE`, and `BRIGHTNESS` when the board has a brightness control
  (both boards).
- Tests (host): `tests/test_rep4_lease.c` (admission, grant, renewal up to
  the cap, user, battery, effects, the geometry of round and rectangular
  screens, the first report; C11 and C2x, ASan/UBSan); `tests/test_elf.c`
  through the manager (power lease plan: release, expiry, user screen-off and
  brightness, LOW and CRITICAL, suspend, stop with no operation left; display
  mode 8: describe, state, arguments, first event, coalescing, GAP, stop, a
  late instance). Mutation: 54 mutants of `power4_lease.c`,
  `display4_state.c`, `power4.c`, `display4.c` and the caller check in
  `manager.c`; 53 killed, 1 equivalent (the token test in renew: a cleared
  slot also has handle 0, which is checked). T1–T3 cover `rep4_display.h`
  and the power minor 1 fields.
- Board (1.85B, `0.3.115-eabi`, 2026-12-09): `run_rep4_diag.py --only
  display --cycles 3`, 7/7 PASS; the application `rep4_display`
  (`examples/rep4_diag_elf/display.c`, public SDK only) writes
  `display.txt`, read with `RE1 APPDATA`. Per cycle 71 checks, 0 failures:
  geometry 360 × 360, round, radius 180, inset 53, not emissive; a brightness
  and a keep-on lease shown in the state 6.7–8.8 ms after acquisition (next
  GUI poll); release of the brightness lease shown 9.3–9.4 ms later; the
  runner's screen-off (as a user) ends keep-on with `UNAVAILABLE`/`USER`, the
  OFF state is reported without `KEPT_ON`, a new keep-on is `DENIED`; after
  screen-on the level is the user's (60 %, equal to `roundie_power.py
  status` before and after). `state()` 5.4–5.5 µs, `renew_lease` 5.8–6.2 µs
  per call; STOP + UNLOAD 36 ms, acquired = released + reclaimed, nothing
  outstanding.
- Found on the board (0.3.114): the OFF state after a user screen-off was
  still reported with `KEPT_ON`, because the effects of the GUI poll were
  updated only at its next iteration. The screen-off path now clears
  keep-on before reporting (`power_gui.c`); the host lease tests had not
  covered the GUI side.
- Cost (measured, temporary instrumentation in a build not committed,
  2000 GUI iterations): the power poll plus the display report take 17.4–
  17.6 µs on average (max 23 µs) without a lease and 20.5–25.6 µs (max 45 µs)
  with one. Executor flood and timer figures unchanged against 0.3.113
  (flood 40.06 ms, timer at most 71 µs, 13 coalesced, 0 dropped). Internal
  heap free before launch 109999 B against 110191 B (−192 B: lease slots,
  display state, the service entry); the largest block is unchanged.
- Energy: a brightness lease changes the backlight only within the user's
  level on LOW battery; keep-on postpones the timeout at most 10 min after
  the last input. Current draw: **PENDING** (battery-only run).
- 1.75C: **BLOCKED** (no board); the emissive flag and the scaled geometry
  are host-tested only.

### 12.4 `input`

Raw pointer events inside the application's view or a canvas, in logical
coordinates: gesture records with `DOWN`, `MOVE`, `UP`, `CANCEL`,
gesture id, and `SWIPE`/`LONG_PRESS` recognitions. System edge gestures take
precedence; the application then receives `CANCEL`. `F_POINTER` (one pointer)
is in the baseline; `F_BUTTONS` reports 0 buttons on both boards (BOOT is the
system key; 1.85B PWR has no MCU signal; 1.75C PWR on GPIO3 is unused,
PENDING).

**Implementation, input 1.0 (E6, 2026-12-29; `include/rep/rep4_input.h`,
`components/roundie_elf/input4.c`, `input4_state.c`).** EXPERIMENTAL until
the ABI 4 freeze.

- Table `{describe, subscribe(instance, flags, handle), latest}`; one
  subscription per instance (`REP_ERR_BUSY` for a second), `flags` must be 0.
  `describe` gives the view size (360 × 360 on both boards), 1 pointer,
  0 buttons, `long_press_ms` 500 and `swipe_min` 60 logical px.
- One event kind, `REP_INPUT_EVENT_POINTER`, as a **state record** of the
  subscription: `correlation` is the gesture id (+1 per gesture), the payload
  holds the position, the start, phase, recognition, duration and the
  previous gesture's id and end (`UP`/`CANCEL`). MOVE is coalesced, and the
  end of a gesture survives coalescing in the next gesture's payload; a
  gesture that begins and ends between two deliveries shows only as a jump of
  the id. **Decision (user, 2026-12-29):** the application receives only the
  current position, not every move in order; the stream FIFO is removed
  (§9.2, X1).
- `LONG_PRESS` once on a MOVE after 500 ms within 12 px of the start, kept to
  the end; `SWIPE_*` on UP for at least 60 px along one axis, twice the cross
  travel, within 800 ms.
- View: until ABI 4 has a `ui` view, the whole screen while an ABI 4
  application runs in the foreground (launcher state ACTIVE, not Home). The
  launcher's application surface feeds the service from the GUI task
  (`roundie_elf_input4_pointer`, `_cancel`). The system edge strips lie on the
  top layer above it, so a gesture that starts on an edge never reaches the
  application; a gesture LVGL takes away (`PRESS_LOST`), the end of the
  ACTIVE state, suspend and stop end the gesture with `CANCEL`. No event
  starts while the instance is suspended.
- Validation: host unit test `tests/test_rep4_units.py` (`input`); the diag
  application `examples/rep4_diag_elf/input.c` (`rep4_input`, report
  `input.txt`). Gesture delivery on the board needs touches: PENDING.

### 12.5 `draw`

`canvas_attach(ui_canvas_widget, format, frames)`, `frame_acquire`,
`frame_submit(dirty_rect)`, `FRAME_DONE` events, `resource_load(index)` as an
operation returning a resource handle. A second submit while one is pending
returns `REP_ERR_BUSY`. Frames are lent buffers (§10.1 rule 4). Scaling to the
panel is the system's job. **PENDING (E6):** frame count, PSRAM bandwidth with
XIP, frame time on both boards.

**Implementation, draw 1.0 canvas (E6, 2026-12-29; `include/rep/rep4_draw.h`,
`components/roundie_elf/draw4.c`, `draw4_state.c`, launcher `render.c`).**
EXPERIMENTAL until the ABI 4 freeze.

- `canvas_attach(instance, widget, format, frames, &handle)`: with `widget`
  0 the canvas is the whole application view (`describe()`: 360 × 360
  logical pixels, RGB565, stride 720) and an open `ui` view makes it
  `REP_ERR_BUSY` (§12.2). With the id of the caller's `ui` `CANVAS` widget
  the canvas is shown in that widget: frames keep the 720 B stride and
  size, `frame_acquire` reports the widget's width and height, and the area
  drawn, submitted (dirty rectangles inside it) and drawn by
  `resource_draw` is that size at the frame's origin; the launcher copies
  it into the widget instead of the view. Another widget type is
  `REP_ERR_INVALID`, an id that is not the caller's `REP_ERR_STALE`. A frame
  submitted after the widget's view is closed is completed and not shown. One canvas per
  instance (a second is `REP_ERR_BUSY`); the handle is a subscription handle,
  so `handle_close` detaches it.
- Frames: 1 or 2 (`frames_max` 2), each 259 200 B in PSRAM, allocated at the
  instance's first attach and freed by the new service `ended` hook, which the
  manager calls after `rep4_core_end` (teardown step 8, after `on_destroy` and
  after every hold). A late write into a frame therefore stays in valid memory.
- `frame_submit`: one submit at a time (`REP_ERR_BUSY` while the previous one is
  not presented); a dirty rectangle must lie inside the canvas; NULL is the
  whole canvas. Suspended: acquire and submit are `REP_ERR_BUSY`.
- Presentation: the GUI task takes the submit under a hold (section 8.4 step 6;
  refused once the instance stops, and the submit is then dropped), copies the
  rectangle into a GUI-owned 259 200 B view buffer (an `lv_canvas` on the
  application surface, created on the first present and freed when the surface
  hides), invalidates that area, releases the hold and posts `FRAME_DONE`
  (state event of the canvas handle; payload index, sequence, submit-to-present
  µs, copy µs). The sequence counts the submits of one canvas from 1; a new
  canvas starts again at 1 (2026-12-29). `draw` is the first service that uses
  holds.
- **Frame quota (user decision 2026-12-29).** Frames count against
  `limits.frame_quota_bytes`, apart from `heap_quota_bytes` (rule 10.1.5).
  `canvas_attach` fails with `REP_ERR_LIMIT` when `frames × frame_bytes`
  exceeds it, and allocates only the frames asked for (kept for a later
  canvas of the instance, freed at teardown). Value: Kconfig
  `ROUNDIE_REP4_FRAME_QUOTA_BYTES`, default 518 400 B, two frames of the
  logical 360 × 360 RGB565 canvas (259 200 B each). Both boards draw that
  canvas (the 1.75C panel, 466 × 466, shows it upscaled), so the value is the
  same on both; it is the current use, not a measured PSRAM budget.
- Resources (`REP_DRAW_F_RESOURCES`, offered when the firmware registers a
  reader; both boards and the desktop do): `resource_load(instance, index,
  &operation)` is an operation (section 8.2) on the application's own package
  (bound at launch to its RPK2 resource section, docs/package-format.md
  "Resources"). The storage worker (io_worker; the desktop's app thread)
  reads the entry through the bounded VFS calls, checks its SHA-256, palette
  padding and pixel indices, and keeps a copy in PSRAM owned by the system.
  Completion: REP_OK with `rep_draw_resource_t` (size, format, palette count,
  bytes), `REP_ERR_INVALID` (no such index or malformed), `REP_ERR_IO`
  (unreadable or digest mismatch: the resource is refused),
  `REP_ERR_LIMIT` (192 KiB of resources per instance), `REP_ERR_NO_MEMORY`.
  At most 8 loads at a time (`REP_ERR_BUSY`). The operation handle is the
  resource handle: the copy is freed on `handle_close`, on stop (the
  operation's release) or at `ended` at the latest; a load still running
  when the instance stops is freed by the worker.
- `resource_draw(instance, canvas, frame, resource, x, y)`: the executor
  draws a loaded resource into an acquired frame (`draw4_state.c`
  `rep4_draw_blit`), clipped to the frame; palette alpha 0 leaves the pixel,
  255 replaces it, other values blend. The application never reads resource
  memory. `REP_ERR_STALE` for anything but a loaded resource of the caller
  (a failed or closed load, another handle), `REP_ERR_BUSY` before the load
  finished, `REP_ERR_INVALID` for a frame not acquired.
- Validation: host unit tests (`tests/test_rep4_draw.c`, blit included;
  `tests/test_packages.py` `test_resources`); diag apps `rep4_draw`
  (`examples/rep4_diag_elf/draw.c`) and `rep4_sprite` (`sprite.c`, resources
  from `tools/hardware_validation/rep4_sprite_resources.py`).
- **Measured (1.85B, 0.3.225-draw, one 12 s smoke, 2026-12-29;
  `trace-archive/e6/draw/`):** 1248 checks pass, 0 fail; 408 full frames at
  34.1 fps; application full-frame render 15.0 ms (max 15.2); the GUI copy of
  a full frame 19.9 ms (max 21.7), submit-to-present 20.5 ms (max 46.0);
  PSRAM 530 KB lower while the canvas exists, back to the pre-launch level
  after unload; stop and unload clean. The copy (PSRAM to PSRAM, about
  13 MB/s, in the GUI task) dominates the frame and blocks the GUI task for
  its duration: navigation responsiveness during drawing is not measured yet
  (PENDING), and presenting straight from the frame or copying only the dirty
  rectangle is the first candidate if it fails the gate. Not checked: the
  picture itself (no camera), the 1.75C, PSRAM bandwidth with XIP.
- **GDMA copy (2026-12-29, 0.3.235-gdma).** The launcher copies a submitted
  band of whole rows (`x` 0, full width, the view's stride) into the view by
  GDMA (`esp_async_memcpy`, AHB, 16 B bursts, PSRAM to PSRAM); other
  rectangles, and any GDMA error, use `memcpy` in the GUI task as before. The
  GUI task starts the copy and goes on; the completion interrupt wakes it, and
  it then invalidates the rectangle and posts `FRAME_DONE`. The frame stays
  the system's (instance hold, no `FRAME_DONE`) until the copy ends, so the
  contract and frame ownership are unchanged; leaving the view waits for a
  running copy (bounded, 1 s; the buffer is kept, never freed, if the copy
  does not end). Frames and the view buffer are allocated 64 B aligned. LVGL
  may redraw the view while a copy runs; that refresh can mix two frames
  until the invalidation that follows. Not chosen: presenting straight from
  the frame, which would change the contract (frames keep their content and
  the view keeps what lies outside the rectangle). Measured on the 1.85B with
  the same `rep4_draw` smoke (`trace-archive/e6/gdma/`): before (0.3.232, CPU
  copy) the GUI spent 19.9 ms per frame (max 23.1) copying, 33.9 fps,
  application render 15.0 ms; after, the GUI spends 0.5 ms per frame (max
  8.8, the first copy with the driver installation; launcher log line
  `view presents=… gui_us_avg=… gui_us_max=…`), 40.1 fps, application render
  12.3 ms, the copy itself 20.8 ms (`copy_us`, now the GDMA time; PSRAM
  bandwidth bound), submit to present 23.2 ms. The first copy of each view is
  compared with its source by the CPU (`checked=1`: equal). Internal heap
  2.3 KB lower after the first copy (the GDMA driver stays installed).
  Not checked: the picture on the panel, navigation during drawing, the 1.75C.
- **Measured, resources (1.85B, 0.3.226-res, one 12 s `rep4_sprite` smoke,
  2026-12-29; `trace-archive/e6/sprite/`):** 618 checks pass, 0 fail.
  Package 80 520 B with 4 resources (73 432 B section: I4 360 × 360
  background, I8 64 × 64 sprite twice, I4 16 × 16 tile), installed in 7.3 s.
  Five loads (four resources and a missing index) completed in 66 ms; the
  corrupted copy was refused with `REP_ERR_IO` and the missing index with
  `REP_ERR_INVALID`; 69 112 B held. 395 frames submitted in about 12 s
  (about 33 fps); one render (background, three tiles, sprite, all through
  `resource_draw`) 27.2 ms (max 29.5) on the executor; GUI copy 17.9 ms;
  `callback_max_us` 57 124 (one FRAME_DONE callback draws up to two frames:
  the diag's pacing, not a service limit). Internal heap unchanged
  (112 775 B before and after); PSRAM 869 KB lower while running, back to the
  exact pre-launch value after unload. Not checked: the picture, the 1.75C,
  navigation during drawing, PSRAM bandwidth with XIP. The 27 ms per-pixel
  palette blit is the first optimisation candidate if the gate needs a
  faster scene.

### 12.6 `audio_out`

v3 semantics (non-blocking `write`, ring, drain, volume as percent of a system
cap) plus state events (`STARTED`, `UNDERRUN`), the end reason in the
tombstone, and preemption by the audio arbiter (§12.7). Suspend revokes the
stream (behaviour change from V10; device test in E4c).

**Status: audio_out 1.0 IMPLEMENTED** (EXPERIMENTAL; `include/rep/rep4_audio_out.h`,
`components/roundie_elf/audio4.c`, `audio4_state.c`; the system stream in
`components/roundie_audio/audio.c` and `platform/linux/audio.c` gained client
sessions). Registered only when the speaker output started
(`roundie_audio_init` returned `ESP_OK`); otherwise `ABSENT`.

- `describe(out)`: rates (8, 16, 24, 32, 48 kHz), `channels_max` 2,
  `prebuffer_ms` 100, `buffer_bytes` 16384 (the ring). Feature `PCM16`.
- `open(rate, channels, volume_percent, out)`: a session is an operation
  (§8.2.1) begun at once; its completion, with `rep_audio_out_end_t`, says
  why it ended: `DRAINED` (`REP_OK`), `SUSPENDED`, `STOPPED`, `PREEMPTED`
  (`REP_ERR_UNAVAILABLE`) or `FAILED` (`REP_ERR_IO`). `BUSY` while another
  session, a tone, the melody or an ABI 3 stream holds the speaker.
- `write` copies whole frames into the ring and returns the bytes taken;
  `UNAVAILABLE` once the session ended (before its completion arrives too),
  `INVALID` after `finish`. `state` reads the phase, buffered and writable
  bytes, underruns. `finish` plays out the rest, then `DRAINED`. Closing the
  handle stops at once, without a completion; the audio task notices it on
  its next pass (`alive()`), at most one poll later.
- Phase changes (`WAITING`, `PLAYING`, `UNDERRUN`, `PAUSED`; `DRAINING`
  after `finish`) are a state event on topic `STATE`, coalesced.
- Playback takes 256 frames at a time (`REP_AUDIO_OUT_CHUNK_FRAMES`); a
  smaller remainder waits for more data or `finish()`. This was already the
  stream's behaviour; the first header text ("ring empty") was wrong and was
  corrected after the board run showed 256 B left at `PAUSED`.
- The audio task calls the service back (phase, alive, ended) with no audio
  lock held; the service's spinlock is never held across a `roundie_audio`
  call or a call that wakes the executor (`op_finish`, `sub_post`).
- Suspend ends the session (`SUSPENDED`, after `on_suspend`); STOP ends it
  (`STOPPED`) after the core closed the handles, and the existing
  `roundie_audio_release_owner` wait still guarantees no stream refers to
  the instance after unload.

Decisions (made during this stage; review before freezing ABI 4):

- **Session = operation.** No new core mechanism: the completion carries
  the end reason, the handle stays readable until closed, `handle_close`
  cancels. The same shape as power leases.
- **Preemption now, by the diagnostic tone and melody only.** They stand in
  for `SYSTEM_ALERT` (§12.7) until alarms exist (E4): a tone or the melody
  ends an ABI 4 session with `PREEMPTED` and plays next (the speaker is
  handed over without a window for another opener). ABI 3 streams keep
  first come, first served, without preemption (no reason can reach them).
- **No volume control in the session.** `volume_percent` is fixed at open,
  as in v3; a `set_volume` can be an additive minor.

Tests:

- Host: `tests/test_rep4_audio.c` (rates, arguments, every end reason and
  result, phase mapping, the state event); `tests/test_elf.c` mode 10
  through the manager with a mocked audio task (arguments, `BUSY` from a
  system sound and from a second session, `UNAVAILABLE` when the output
  failed, frame-aligned writes, foreign pointers, state, coalesced state
  events, `finish` and `DRAINED`, `PREEMPTED`, `FAILED`, close without a
  completion and `BUSY` until the audio task released the stream,
  `SUSPENDED` delivered after resume, STOP leaving no stream and no
  subscription). T1–T3 cover `rep4_audio_out.h` (host compilers and Xtensa).
- Mutation: 28 mutants of `audio4_state.c` and `audio4.c`; 27 killed, 1
  equivalent: the `finished` test in `session_stream` (`client_ended` clears
  the session before the operation finishes, so a finished operation never
  matches the session). `open` refusing a stopping instance before touching
  the speaker survived at first (the result code was the same); the test now
  also checks that no stream was opened.
- Board (1.85B, 0.3.130): application `rep4_audio_out`
  (`examples/rep4_diag_elf/audio_out.c`, public SDK only) and
  `run_rep4_diag.py --only audio_out`; the result comes from
  `audio_out.txt`, read with `RE1 APPDATA`, and the runner's own RA1 and
  accounting replies. Per run 122–124 checks: describe and arguments; 1 s
  of tone, a second open `BUSY`, `finish`, `DRAINED` without underrun;
  200 ms written then nothing: `UNDERRUN`, then `PAUSED` with the 256 B
  remainder; fed again until `PLAYING`; the runner's RA1 tone (880 Hz,
  1.5 s) ends the session `PREEMPTED`; `open` is `BUSY` until the tone is
  over; suspend and resume by the runner end the next session `SUSPENDED`;
  a session closed by handle frees the speaker; STOP + UNLOAD with acquired
  = released + reclaimed and no system stream left (RA1 `stream` 0).
  3 of 3 runs PASS.
- Measured (1.85B, 0.3.130, 3 runs; the application's tick is the 50 ms
  timer minimum): open to `PLAYING` 59.3–59.5 ms (prebuffer filled at once:
  codec start); `finish` to `DRAINED` 495.8 ms for 472 ms in the ring
  (+24 ms: DMA and the last chunk); underrun to `PAUSED` 501.5–501.6 ms
  (500 ms configured); `write` of up to 2048 B 41.7–42.4 µs including two
  `monotonic_us` calls; 31 refused opens at 50 ms during the 1.5 s tone;
  handle close to a successful `open` 49.5 ms (one tick: an upper bound);
  callback at most 1.7 ms (filling the ring); load 9.8 ms, unload 0.53 ms.
  Internal heap free unchanged by a session (106719 B before, during and
  after; 96 B less than 0.3.129's 106815 B: service table and state); total
  free heap −26.9 kB during a session (the 16 kB ring and the ELF), restored
  after unload.

### 12.7 Audio path arbiter (shared by `audio_out`, `audio_in`, `media`, system sounds)

- The arbitrated resource is the I²S clock domain, owned by the audio task;
  output and input sessions are its clients. Revoking the domain revokes every
  session on it (reason `CLOCK`). The atomic `busy` flag of today
  (`audio.c:404-407`, first come first served, no preemption) is replaced by
  arbitration under the same lock as handle validation.
- One arbiter owns the I²S clocks and both codecs. Priorities: `RECOVERY` >
  `SYSTEM_ALERT` (alarms, E4) > `FOREGROUND_APP` > `SYSTEM_FEEDBACK`.
- Output: one owner. Input: one owner. Duplex (one output and one input open at
  once) only with `F_DUPLEX` and only at the same sample rate, because MCLK,
  BCLK and LRCK are shared (V13). A request at another rate while the other
  direction runs returns `REP_ERR_BUSY`.
- An alarm preempts output immediately; it preempts input only if the alert
  needs the clocks at another rate.
- **Duplex, 1.85B (fact, 0.3.152–0.3.164):** IDF creates the I²S pair full
  duplex (the RX channel is switched to slave of TX). Recording while the
  speaker plays at the same rate gave 0 overruns and 0 underruns; the
  1 kHz tone played by `audio_out` is heard by `audio_in` at 344–455 LSB
  (volume 60, half-scale sine) against 2 LSB without it (§12.8). 1.75C:
  **BLOCKED** (no board).
- **Status:** a rate claim (`roundie_audio_rate_claim`, under one spinlock)
  records the rate of each direction. A direction opening at another rate
  than the running one is refused: `audio_in.open` and `audio_out.open`
  return `REP_ERR_BUSY` (host test and board). System sounds (diagnostic
  tone, melody) take the input's rate when a capture runs, so they never
  end a recording. Output preemption: the diagnostic tone and melody preempt
  an ABI 4 `audio_out` session (§12.6). Not implemented: alarms (E4),
  priorities beyond that, `PREEMPTED` and `REVOKED` for `audio_in` (the
  reasons exist; nothing produces them yet).

**Known log line (cause analysed 2026-12-29).** Each codec open logs
`E i2s_common: i2s_channel_disable: the channel has not been enabled yet`
once per direction. `esp_codec_dev` 1.6.2 (`_i2s_data_set_fmt`,
`platform/audio_codec_data_i2s.c`) disables the I²S channel before it
reconfigures it, without checking whether the channel is enabled, and ignores
the result; after a close (or at boot) the channel is disabled. It is logged
at open, not at close, and does not affect the stream. Not fixed: the check
belongs in the pinned third-party component.

### 12.8 `audio_in`

`open(rate, channels, flags)`, `read(buffer, capacity)` (copy-out, never
blocks), optional coalesced `LEVEL` events. Permission `MIC`; indicator and
global switch per §7.1. `describe`: rates, channels, populated microphones,
ring size, warm-up.

**Status: IMPLEMENTED, EXPERIMENTAL (ABI 4 not frozen).** Header
`include/rep/rep4_audio_in.h` (major 1, minor 0, features `F_PCM16`,
`F_DUPLEX`); service `components/roundie_elf/audio_in4.c` with pure parts in
`audio_in4_state.c`; capture engine `components/roundie_audio/capture.c`.

- Engine (decision): one capture task (`audio_in`, priority 4, unpinned)
  reads 256-frame stereo chunks from the ES7210, converts them to the
  session's channel count and stores whole chunks in a 16 KiB PSRAM ring
  (256 ms at 16 kHz stereo); a chunk that does not fit is dropped and counted
  as an overrun. `read` copies whole frames out under a mutex never held
  across codec calls. The codec always runs 16-bit stereo, as the speaker
  does, because the clocks are shared.
- Warm-up (fact, 1.85B, 0.3.157–0.3.159): `es7210_stop` powers the inputs
  down; on the next start the output saturates for about 32 ms, then a DC
  offset decays with a time constant of about 33 ms at 16 kHz (constant in
  samples: high-pass filter). The engine drops the first 320 ms and at
  least 5120 frames (`ROUNDIE_AUDIO_CAPTURE_WARMUP_*`); residual DC after
  that is at most 6 LSB. Open to first data 370–450 ms (740 ms at 8 kHz).
- Gain (fact): esp_codec_dev 1.6.2 does not store the ES7210 gain and
  `esp_codec_dev_open` reapplies 0 dB (registers 0x43/0x44 read 0x10 during
  capture). The 1.85B board code sets 30 dB after creating the device
  (`BOARD_MIC_GAIN_DB`); the registers then read 0x1A. Silence floor at
  30 dB: RMS 10–12 LSB at 8/16/32/48 kHz, 37–39 LSB at 24 kHz (observed,
  cause not established).
- Codec open and the executor (fact, 0.3.161–0.3.164): `esp_codec_dev_open`
  takes 68–89 ms. Woken by `open` from an application callback, the capture
  task at priority 4 held core 1 for 39–56 ms of it, so `on_start` took
  49 ms and the runtime's `callback_max_us` was 56.8 ms. The task now opens
  the codec at priority 1, below the Application Executor; the wake returns
  in 52–61 µs, `on_start` takes 0.4 ms, `callback_max_us` 2.0 ms. Which part
  of the open keeps the CPU is not established (I²C waits on semaphores).
- Permission (decision for the MVP): declaring `MIC` in the manifest grants
  it (`service_info.permission` = `GRANTED`); without it `service_get`
  returns `REP_ERR_DENIED`. Manager shows the permissions of a selected
  package (2026-12-29).
- Global switch and indicator (2026-12-30): quick settings has "Mikrofon"
  (kept in NVS `audio`/`mic`; absent means on, unreadable means off). Off:
  a running session ends `REVOKED` with `REP_ERR_DENIED`, `open` returns
  `REP_ERR_DENIED`, and the capture path stays off for system clients too.
  While the capture path is active the launcher shows a red "MIKROFON" label
  on the top layer. **PENDING:** the per-application switch; the switch and
  the indicator by finger and eye on a device.
- End reasons: suspend `SUSPENDED`, stop `STOPPED`, codec failure `FAILED`
  (`REP_ERR_IO`); the completion carries the session's overruns and frames.
  A handle closed by the application ends the capture with no completion.
- Host tests: `tests/test_rep4_audio_in.c` (arguments, end-reason mapping,
  state, level event) and `test_elf.c` mode 11 (permission refused without
  `MIC`, arguments, `BUSY` for a second session and for a speaker at
  another rate, `read` of whole frames, state, coalesced level events,
  failure, close, suspend, stop leaving no capture and no subscription).
  T1–T3 cover `rep4_audio_in.h` (8 targets, host compilers, C++).
- Mutation: 6 mutants of `audio_in4.c`/`audio_in4_state.c`, 4 killed, 2
  equivalent: skipping the level post when nobody subscribes (an
  optimisation; posting to no subscriber is a no-op) and clearing the
  early-end serial (serials are never reused).
- Board (1.85B, 0.3.164): application `rep4_audio_in`
  (`examples/rep4_diag_elf/audio_in.c`, public SDK only) and
  `run_rep4_diag.py --only audio_in`; the result comes from `audio_in.txt`
  (RE1 APPDATA) and the runner's RA1 `STATUS` (`capture` 0 after unload).
  Per run 446 checks: discovery, permission, describe and arguments; 1 s at
  16 kHz stereo with read + buffered = frames and no overrun; a second open
  `BUSY`; `audio_out` at 8 kHz `BUSY`; a 1 kHz sine through `audio_out` at
  16 kHz heard in the recording (TONE_RATIO 8 required; measured 344–455 LSB
  against 2 LSB, i.e. above 150×); runner suspend and resume end the
  session `SUSPENDED`; a session closed by handle frees the microphones
  (open again after 100–110 ms); STOP + UNLOAD with acquired = released +
  reclaimed. 3 of 3 runs PASS; `audio_out` 3 of 3 PASS on the same image.
- Measured (0.3.164, 3 runs, 50 ms tick): `read` of up to 2048 B 34 µs mean
  including two `monotonic_us` calls; quiet level 8–9 LSB mean absolute
  value; slowest callback in the application 2.0 ms (reading and analysing
  50 ms of audio).
- **PENDING (needs the user):** which physical microphone feeds which
  channel (tap test near each port; criterion: documented mapping).
- **Hypothesis:** a single spike (up to 29696) in the first session after a
  rate change, when the speaker also reopens at the new rate, is the ES8311
  reconfiguring (acoustic pop). Not verified.

### 12.9 `motion`

`subscribe(sensors, period_us, flags)` (granted period returned), `read_latest`,
`read_batch` with `F_BATCH`; derived `F_ORIENTATION`, `F_TAP`,
`F_WAKE_ON_MOTION`, `F_STEPS`, each off until verified on the actual QMI8658
variant and interrupt wiring (roadmap E5). The sensor runs only while some
subscription (system or application) is active.

**Status: motion 1.0 IMPLEMENTED** (EXPERIMENTAL; `include/rep/rep4_motion.h`,
`components/roundie_elf/motion4.c`, `motion4_state.c`; driver
`components/roundie_board/qmi8658.c` behind `roundie_board_motion_*` and
`ROUNDIE_BOARD_CAP_MOTION`).

- `describe(out)`: sensors present (`ACCEL`, `GYRO`), the granted period
  range (20 ms – 1 s), the ranges (±8000 mg, ±512 dps). Features: `ACCEL`,
  `GYRO`. The derived features are not offered.
- `subscribe(sensors, period_us)`: one subscription in the system (the MVP
  runs one application); the period is clamped and returned. `INVALID` for 0,
  unknown bits or period 0, `UNSUPPORTED` for an absent sensor, `BUSY` while
  another subscription holds the sensor (a closed one is reclaimed first).
  Closing the handle or STOP releases it; demand 0 stops the sensor.
- Samples: `REP_MOTION_EVENT_SAMPLE` as a **state** event (latest value,
  `F_COALESCED`), not a stream (decisions below); sequence in `revision`,
  sample time in `monotonic_us`. Suspension stops the sensor (demand 0);
  after resume the first sample carries `F_GAP`.
- `latest(handle, out)`: the last sample, `UNAVAILABLE` before the first or
  after close; allowed during STOP like the other reads.
- Source: a sampler task (`main.c`, 2560 B stack, priority 4, pinned to
  `ROUNDIE_ELF_EXECUTOR_CORE`, an internal constant shared with the
  executor, not ABI) that sleeps on a notification while nobody subscribes,
  starts the sensor at the demanded rate (output rate at least twice the
  sampling rate), reads and posts with `xTaskDelayUntil`. Lock order: the motion lock, then
  the runtime lock. `SERVICES4_MAX` grew from 4 to 17 (one entry per catalog
  ID): with 4 the service was not registered (found on the board).

Decisions (made during this stage; review before freezing ABI 4). Three
of them depart from the catalog as first written; each is kept only with the
cost to future applications stated, and §6 and §9 record them as decisions,
not as the original design:

- **Rate unit 0.1 dps**, not mdps (§6). Why: the sample is six `int16_t`;
  in mdps the range ends at ±32.7 dps, below a wrist turn (hundreds of dps)
  and far below the chip's ±512 dps range. Cost: a step of 0.1 dps against
  0.0156 dps from the chip at ±512 dps. Its quantization noise (0.029 dps
  RMS) is below the sensor's own noise at 56 Hz (13 mdps/√Hz over about
  28 Hz: 0.069 dps RMS), so orientation, gesture and step use lose nothing
  measurable; slow-bias work (a heading held for minutes) relies on that
  noise to dither the step, an assumption not measured. Alternatives
  rejected for 1.0: `int32_t` mdps (12 more bytes per sample on every
  event, for a precision no current application asks for), a scale field
  (every consumer handles units). An application that needs raw counts gets
  them from `read_batch` in a later minor, with the scale in its record.
- **Samples as a state event**, not a stream (§9.2 lists motion batches as
  stream events). Why: a 50 Hz stream through the per-instance FIFO is best
  effort anyway (drop oldest), so it gives neither every sample nor the
  newest one promptly to a slow application; tilt and orientation, the
  common use, want the newest. Cost: an application needing every sample
  (step or gesture recognition, logging) cannot get it from 1.0; it sees
  `F_COALESCED` when it falls behind. Lossless delivery is `read_batch`'s
  job (§9.4: sources faster than the delivery rate are offered as rings).
- **No `read_batch` / `F_BATCH` in 1.0.** Why: no current application needs
  it, and the FIFO analysis below shows it changes the driver mode, so it
  is designed together with that. Cost: the motion logger of §14 is not
  possible on 1.0. Planned as minor 1.1 with the measurements below.
- **Polling, no interrupt.** INT wiring is unverified on both boards.
- **Sampler on the executor's core.** Measured (1.85B, temporary probes, not
  committed): woken from core 0 the executor ran 3.4 ms after the post on
  average (max 6.2 ms), with the screen on or off; from core 1 0.15 ms.
  Pinning is an optimization for this producer only. Cause (E5a, verified
  with a SystemView trace, docs/performance-tracing.md §4): only core 0
  counts ticks, so the executor's tick timeout makes it ready on core 0
  without an interrupt to core 1, which runs it at its own tick half a
  period later (median 4991 µs at 100 Hz); a post from core 0 in that
  interval does not interrupt core 1 either. With the sampler on core 1
  both see the same tick. Since 0.3.149 an application deadline below
  10 ms ends the executor's wait with an esp_timer instead (§6 there).

Driver (verified on the 1.85B, 0.3.131–0.3.139). The chip reads WHO_AM_I
0x05 and REVISION_ID 0x7C: the QMI8658**A** (datasheet rev A, QST 2022).
The C datasheet (rev 0.9, REVISION_ID 0x79) differs in timings and the
locking procedure; an earlier review used it and was corrected.

- Reset and configuration: soft reset at board start, then nothing for the
  system turn-on time (15 ms, tables 7–8); the sampler task, not the boot,
  configures (register 0x4D checked for 0x80, auto-increment, CTRL8 bit 7
  for the CTRL9 handshake in STATUSINT, power-down). Without CTRL8 bit 7
  every CTRL9 command timed out (0.3.131–0.3.132); with the chip in
  power-down too (0.3.132: the oscillator is off), so a start leaves
  power-down and waits 15 ms before a command.
- Idle: power-down (CTRL1 SensorDisable), typical 6 µA against 15 µA with
  the sensors merely off (table 31); before, idle was the latter. Not
  measured on the board (no current measurement here).
- Settle: accelerometer 3 ms + 3/ODR, gyroscope 150 ms + 3/ODR at the
  gyroscope's rate (tables 7–8); replaces 40 ms and a dropped first output.
- Locking (section 13): AHB clock gating off while running (CTRL9 0x12 with
  CAL1_L 1, back on at stop), `syncSmpl` in CTRL7, one 20-byte burst from
  STATUSINT to GZ_H. Reading STATUSINT with Avail set locks the sample;
  reading GZ_H releases it. The data bytes follow STATUSINT by 7 bytes on
  the bus (630 µs at 100 kHz), longer than the 12–48 µs lock delay at these
  rates (tables 40–41). Mixed (torn) samples are thereby excluded by the
  datasheet's mechanism; no torn sample was ever identified, so the gain is
  not measured.
- Fresh against re-read: valid only with STATUSINT Avail, STATUS0 aDA (gDA
  for the gyroscope) and a sample time stamp (24-bit output counter, 0x30)
  that moved since the last valid read. Per run the driver logs reads,
  fresh, without aDA, same stamp, the counter advance, recoveries and
  backward stamps. 0.3.139, three full runs: every read fresh, 0 same stamp,
  0 backward; the counter advanced 2.22 outputs per read at 20 ms
  (56.05 Hz, expected 1.12 × 2) and 2.65 at 100 ms (28.0 Hz). Six-axis
  repeats of the previous sample (3–14 per run) are thus fresh outputs that
  quantize alike at rest, confirming the earlier hypothesis.
- **First start after the chip's reset** (reproduced on every boot,
  0.3.133–0.3.138): the first output is not a sample (z 188 mg, stamp
  197379 each time) and the outputs then stop (STATUSINT 0x03, the stamp
  frozen for 1000 reads). The section 13.5 release (syncSmpl off, 1 ms,
  read GZ_H) did not restart them (498 attempts); a stop and a start did,
  every time. The sampler therefore runs the accelerometer once at its first
  stop after boot (start, settle, one read, stop: about 35 ms, off the boot
  path), and a read that sees the stamp twice unchanged does a stop and a
  start (counted as recoveries; 0 in 0.3.139's three runs). Cause unknown;
  the earlier note "once after boot later than 40 ms" was this effect.
- The same chip's datasheet: FIFO is **not available with `syncSmpl`**
  (section 6.1); CTRL7 0x82 runs the gyroscope alone (the driver keeps the
  accelerometer on, the service masks it).

FIFO and batching (analysis, datasheet A sections 6.2 and 8; not
implemented). The FIFO (1536 B; 16–128 samples per sensor; 12 bytes per
6DOF sample; FIFO, stream or bypass mode; watermark and count readable
over I²C, so no INT pin is needed) works only without `syncSmpl`, where each
FIFO entry is one sample by construction (assumption: the datasheet does not
state it). Compared at 20 ms with both sensors, ODR 56.05 Hz:

| | now (one locked read per sample) | FIFO, read every 16 samples |
|---|---|---|
| Bytes on the bus | 50 × 20 B = 1000 B/s | 56 × 12 B = 673 B/s (+ 3 header reads) |
| Bus time at 100 kHz | 11 % (2.2–2.3 ms per read) | about 7.5 %, in 18 ms bursts |
| Sampler wake-ups | 50/s | 3.5/s |
| Samples kept | the latest | every output |

Batching pays only where the consumer takes batches: with the state event
the executor still wakes per sample. It belongs with `read_batch` (1.1),
where it also removes most sampler wake-ups (energy, Symbian efficiency).
The bursts must stay short for the shared bus: a 768-byte read holds it
70 ms at 100 kHz, longer than a touch read may wait, so reads are split
(16 samples, 18 ms). **PENDING** (with 1.1): method, FIFO mode at
56 Hz/16-sample watermark, record bursts, wake-ups, sample loss and touch
latency; criterion, no lost output, no gap above one burst, touch latency
unchanged.

I²C at 400 kHz (**PENDING**, not changed). The bus runs at 100 kHz
(`BOARD_I2C_DEVICE_HZ`). The QMI8658A allows 400 kHz; the other devices'
limits are to be checked against their datasheets (CST816S, PCF85063,
BQ27220, ES8311). Electrically the bus has 2.2 kΩ external pull-ups and
unknown capacitance: fast mode needs rise times of at most 300 ns, that is
about 160 pF at most with 2.2 kΩ. Method: oscilloscope on SCL/SDA at
400 kHz with every device attached, then the full regression and an I²C
error count over an hour. Criterion: rise time ≤ 300 ns, no NACK or
timeout. Expected gain: an IMU read from 2.3 ms to about 0.6 ms, also for
the touch, gauge and RTC reads.

Baseline for performance regression (1.85B, `run_rep4_diag.py --only motion
--cycles 3`, three runs each; reports kept outside the repository). "Before":
0.3.130 (40 ms settle, STATUS0 reads, no locking); "after": 0.3.139.

| Measurement | before | after |
|---|---|---|
| Subscribe to first sample, accelerometer, 20 ms | 67–81 ms | 79–82 ms |
| Subscribe to first sample, both, 100 ms | 302 ms | 342 ms |
| Subscribe to first sample, gyroscope only, 100 ms | 300 ms | 410 ms |
| Subscribe to first sample, both, 20 ms (load) | 162 ms | 222 ms |
| Resume to first sample (`gap_us`) | 82 ms | 82 ms |
| Sample to callback, mean / max, 1000 samples at 20 ms | 131–132 / 233–237 µs | 131–132 / 227–238 µs |
| Interval max at 20 ms; late (> 1.5 periods) | 26.2 ms; 0 | 20.4–26.2 ms; 0 |
| z at rest, min–max | 1034–1039 mg | 1034–1038 mg |
| RTC read (I²C contender) median / max, idle | 1687 / 1722–1728 µs | 1700–1701 / 1726–1728 µs |
| RTC read median / p90 / max, both sensors at 20 ms | 1689 / 1693 / 1695–1722 µs | 1701 / 1706–1739 / 1720–1743 µs |
| GUI frame mean / max, idle | 40.0 / 41.1–41.7 ms | 40.0 / 41.1–41.2 ms |
| GUI frame mean / max, both at 20 ms | 40.0 / 41.1 ms | 40.0 / 41.1 ms |
| Load, application | 9.96–10.04 ms | 9.76–9.92 ms (19.1 on the first after boot) |

The later first samples are the datasheet's gyroscope turn-on (150 ms
against the 40 ms used before); before, outputs inside it were reported. The
RTC read is 13 µs slower in both columns of "after", so not because of the
sampler (another firmware build; not investigated). Under the sampler at its
maximum rate the RTC read's p90 grows by 5–38 µs and its maximum by 0–21 µs:
consistent with an occasional wait behind a 2.3 ms IMU read but far rarer
than 11 % bus use predicts. Hypothesis: the console request and the sampler
tick are phase-locked, so this probe underestimates contention. Touch reads
were not measured (they need a touch); by construction they can wait one
IMU read, at most 2.3 ms. **PENDING:** touch latency under the sampler, with
an injected or physical touch.

Tests:

- Host: `tests/test_rep4_motion.c` (configure, admission and clamping,
  BUSY and reclaim, demand, pause and GAP, sample masking, negative time,
  conversion with the STATUSINT and STATUS0 bits, the axis maps of both
  boards, full scale, output-rate boundaries, settle times, the time stamp); `tests/test_elf.c` mode 9 through the manager
  (no subscriber, the first sample masked, an invalid reading, coalescing,
  suspend to demand 0, resume, GAP, close and resubscribe, STOP). T1–T3 cover
  `rep4_motion.h`.
- Mutation: 41 mutants of `motion4_state.c`, `motion4.c` and `qmi8658.c`;
  38 killed, 3 equivalent: the paused flag cleared on hold (a hold always
  follows a release, which clears it), the instance test in `latest` (one
  instance in the MVP; the open-subscription test covers it), saturation in
  the conversion (±8 g and ±512 dps stay inside `int16_t`). Datasheet-A
  change: 8 more mutants of `qmi8658.c` (Avail ignored, the gyroscope and
  accelerometer turn-on, the 6DOF rate table, 3/ODR, the stamp and status
  offsets, the unknown rate code), all killed.
- Board (1.85B): application `rep4_motion` (`examples/rep4_diag_elf/motion.c`,
  public SDK only) and `run_rep4_diag.py --only motion`; the result comes from
  `motion.txt`, read with `RE1 APPDATA`. Per run 531 checks: describe and
  arguments; 100 samples at the minimum period (accelerometer only, granted
  20 ms, |g| 800–1200 mg, no full-scale sample, z spread below 100 mg,
  sequence and interval); `latest()` timing; close, then `UNAVAILABLE` and no
  event for 500 ms; 20 samples with the gyroscope at 100 ms (at rest below
  10 dps); suspend by the runner, then resume: `F_GAP`, a fresh sample, no
  event while suspended; STOP + UNLOAD with acquired = released + reclaimed.
- Measured (1.85B, 0.3.123–0.3.129): intervals 19.9–20.0 ms and 100.0 ms;
  sample to callback 118–121 µs mean, max 233 µs; `latest()` 8.5 µs; the
  first sample after resume 22–82 ms (sensor start plus settling); a read
  holds the 100 kHz shared I²C bus 2.2 ms (max 2.22 ms; 19 bytes then, 20
  since 0.3.131, about 0.09 ms more, computed), 11 % of the bus at the 20 ms
  minimum; sampler stack 1300 B used of 2560. Executor flood and
  timers unchanged (flood 40.06 ms, timer at most 74 µs). Internal heap free
  before launch 106815 B against 109999 B on 0.3.115 (−3184 B: sampler task
  and stack, service table, driver); the largest block 32768 B against 36864.

**PENDING:** six orientations (axis signs; the 1.85B map is the identity, an
assumption checked only screen-up); current draw with the sensor running, in
power-down and merely off (battery-only run); touch and audio during
sampling; I²C at 400 kHz; FIFO with `read_batch` (1.1); the cause of the
stopped outputs after the chip's reset. 1.75C **BLOCKED** (no board; its
rotated map is an assumption from the earlier port, and its chip variant,
A or C, and the first-start behaviour are unknown).

### 12.10 `power`

`battery`: percent with validity, flags (`PRESENT`, `CHARGING`,
`EXTERNAL_POWER`, `FULL`, `LOW`, `CRITICAL`), voltage (`F_VOLTAGE`), current
(`F_CURRENT`), temperature (`F_TEMPERATURE`), the power source (`F_SOURCE`)
and charge completion (`F_FULL`). Change events with hysteresis. Leases per
§11.

**Status: power 1.1 IMPLEMENTED** (EXPERIMENTAL; `include/rep/rep4_power.h`,
`components/roundie_elf/power4.c`, `power4_state.c`). Minor 1 adds the
keep-on and brightness leases (§11.3, `power4_lease.c`); the table reports
minor 1, and `service_get(POWER, 1, 2)` is `UNSUPPORTED`.

- Table: `battery(out)` returns a copy of the latest sample and never touches
  the hardware; `subscribe(REP_POWER_TOPIC_BATTERY, 0, &handle)` delivers
  `REP_POWER_EVENT_BATTERY` as a state event. Each reading carries a
  `*_VALID` flag; what the device can report at all is in `features[0]` of
  `service_info`. The application never learns the chip or the board.
- Source (decision): the existing sensor task in `main.c` samples the battery
  every 5 s, as before; it passes a board-neutral `roundie_elf_power_sample_t`
  to `roundie_elf_power4_update()`. The service adds no I²C transaction, task,
  timer or wake-up. A board declares its senses in
  `ROUNDIE_BOARD_BATTERY_SENSES` (`roundie_board_config.h`); `main.c` maps
  them to feature bits once, before the core is built.
- Per board:
  - 1.85B (BQ27220): features `BATTERY | PERCENT | VOLTAGE | CURRENT |
    TEMPERATURE` (31). Verified fact (2026-12-09, `roundie_gauge.py battery`
    on USB): 4105 mV, 32 %, 0 mA, `charging = 0`, FC not set. The board has no
    VBUS sense and no reliable charge-complete bit, so `F_SOURCE` and
    `F_FULL` are absent; without `F_SOURCE`, `EXTERNAL_POWER` is reported only
    while `CHARGING` (header rule).
  - 1.75C (AXP2101): `BATTERY | PERCENT | VOLTAGE | SOURCE | FULL` (0x67);
    the percent is the PMIC's estimate (`ESTIMATED`). VBUS good is register
    0x00 bit 5 and charge done register 0x01 bits 2..0 == 4 (register dumps
    from the board audit; `tests/test_board_1_75c.c`). On the board:
    **BLOCKED** (no board).
- Semantics: `LOW` at or below 15 %, `CRITICAL` at or below 5 %, each cleared
  at or above threshold + 3 %. An event follows a change of any flag or of
  the percent, or a move by the dead band (20 mV, 20 mA, 0.5 °C) from the
  last *reported* value; `battery()` returns the latest sample with the
  revision of the last reported change. A chip that stops answering makes
  `battery()` return `REP_ERR_UNAVAILABLE` (struct zeroed) without an event;
  its return is reported even with unchanged values.
- Event time (decision after measurement): the event's `monotonic_us` is the
  time it was posted; the sample time is `battery().sampled_us`. With the
  sample time, the executor's delivery-latency statistic read 38–63 s on the
  1.85B (0.3.111), because a reported sample can be minutes old.
- Subscriptions are a core mechanism, not a power one (`rep4_core.c`
  `rep4_core_sub_*`), for later state topics: up to `REP4_SUB_SLOTS` (8) per
  instance, each holding one handle and one STATE record from the shared 32;
  `REP_ERR_LIMIT` when either is exhausted. The current state follows a new
  subscription at once. While suspended, the latest update waits and arrives
  with `REP_EVENT_F_GAP`; STOP closes them with `REP_ERR_STOPPING` and they
  count as reclaimed resources. Lock order: the power lock, then the runtime
  lock; a subscription's first event and a newer update are posted under the
  power lock, so an old state never overwrites a newer one.
- Contract: no change to the ABI 4 foundation (`rep4.h`) was needed: the
  table, the state-event class and the handle types sufficed.
- Tests (host): `tests/test_rep4_power.c` (flags, hysteresis, dead bands,
  source with and without a sense line, loss and return, event record; C11
  and C2x, ASan/UBSan); `test_subscriptions` in `tests/test_rep4_core.c`
  (coalescing, topic filter, close, suspend, limits, stop, next instance);
  mode 7 in `tests/test_elf.c` through the manager (declaration, arguments,
  first event, dead band, coalescing, close in a callback, late subscription,
  suspend, loss, stop, limits, accounting). Mutation: 37 mutants of
  `power4_state.c`, `power4.c` and the core subscription code; 34 killed at
  first, one more after a test for "back with unchanged values"; 3
  equivalent (the phase checks in `sub_post`/`sub_post_handle` and the
  `open` test in `sub_of`: STOP and the end of an instance zero the slots,
  so no open subscription exists outside ACTIVE and SUSPENDED; the checks
  stay as defence). T1–T3 cover `rep4_power.h`.
- Board (1.85B, `0.3.113-eabi`, 2026-12-09): `run_rep4_diag.py --only
  power,diag --cycles 3`, 21/21 PASS. The application `rep4_power`
  (`examples/rep4_diag_elf/power.c`, public SDK only) writes `power.txt`
  through the storage service; the runner reads it with `RE1 APPDATA`
  (development builds), so no log line decides the result. Per cycle: 30
  checks, 0 failures; the reading equals the gauge's own report (4105 mV,
  32 %, not charging, present); `battery()` 5.4–6.0 µs per call; first event
  300–404 µs after `subscribe`; limit 8 discovered at run time; STOP + UNLOAD
  44 ms, nothing outstanding. Executor: flood and timer figures unchanged
  against 0.3.110 (flood latency 40.06 ms, timer latency at most 72 µs, 13
  coalesced, 0 dropped). Internal heap free before launch: 110191 B against
  110623 B on 0.3.110 (−432 B: subscription slots in the core, the power
  state, the service entry); the largest block is unchanged (36864 B).
  A first build kept the `APPDATA` buffers static (−2416 B, largest block
  −2 KiB, 0.3.111–0.3.112); they are now allocated in PSRAM per command.
- Energy: no extra sampling or wake-up by design; an event wakes the executor
  only when the reported state changes (one event in 12 s at a steady
  battery on the board). Current draw not measured: the board ran on USB.
  **PENDING**: a battery-only run.
- **PENDING (physical interaction)**: change events on the board when USB is
  plugged and unplugged, a charging transition, and a `LOW` crossing. The
  logic is host-tested; the board run saw only the first event.

### 12.11 `time` and `deadline`

`time`: `now` (local days, milliseconds, UTC offset, flags `VALID`,
`PERSISTS_POWER_LOSS`, `SYNCED`), events `MINUTE`, `CHANGED`, `ZONE_CHANGED`.

`deadline`: arm, read, cancel only. Records are keyed by package ID, a logical
key and the package digest, kept across a crash restart (RTC no-init with CRC,
or NVS), purged on uninstall, and not fired for a different digest. Cancel and
fire are linearized under the deadline lock; cancel after fire returns
`REP_ERR_STALE` with reason "fired". Firing never runs application code; it
uses the audio arbiter at `SYSTEM_ALERT` and a system notification.

**Implemented (E4a, 2026-12-29).** `time` 1.0 has `now` only (`rep4_time.h`);
the events are not implemented. `deadline` 1.0 (`rep4_deadline.h`): relative
`arm` (1 s to 7 days), `read`, `cancel`; 4 records per package, 8 in all, keys
of 1..16 bytes. The table lives in RTC no-init memory with a checksum and is
timed by the RTC timer, so it survives a software restart, not a power loss.
Removing a package, or installing another ELF digest, drops its records. A
due record is fired by the GUI task (an `esp_timer` wakes it): a full-screen
notification with an OK button and a 880 Hz tone of 3 s at the system cap. The record is FIRED
until acknowledged. Every light sleep (menu "Uśpij", safety, diagnostics)
sets its timer to the next armed deadline or alarm; the timer wake keeps the
screen off and the notification then turns it on (2026-12-29; the first
version refused only timed diagnostic sleeps, so "Uśpij" could delay one by up
to the safety wake). Run once on the 1.85B with the user's permission
(2026-12-29, 0.3.242): `SLEEP 600` with an alarm due 80 s later woke by the
timer after 79 991 ms and the screen was on.
A firing deadline turns a screen that is off back on (the power manager's
screen-on request, as for the battery alert). Not done: the tone is not
repeated, and `cancel` after fire returns `REP_ERR_STALE` without a reason.

**Wall-clock alarms (small E3, EXPERIMENTAL, 2026-12-29; coordinator's choice
of scope, the user's decision on full E3 is open).** `deadline` 1.1, feature
`REP_DEADLINE_F_ABSOLUTE`: `arm_at(key, utc_seconds)`, up to 7 days ahead,
refused with `REP_ERR_UNAVAILABLE` without a trusted time. Alarms are stored
in NVS (namespace `deadline`, blob `alarms`, version 1 with a checksum;
`roundie_deadline_store_t`), written by `system_worker` only when the content
changes. A blob of another version or a damaged one is ignored and stays in
flash until an alarm changes. An alarm waits while the time is unknown and
fires late if its time passed. No Manager protocol and no `settings` service:
full E3 can add them beside this format; removing the feature means dropping
`arm_at` and erasing the one key.

### 12.12 `storage`

Blob (v1 semantics, 512 B) and private files under `/storage/app-data/<id>`:
`open`, `read`, `write`, `close`, `remove`, `list` as operations on `io_worker`,
copy-in/copy-out (§10), per-application quota, relative paths only (`..` and
absolute paths refused). Application operations have their own bounded queue,
separate from `io_worker`'s 2-slot USB queue (`io_worker.c:37`), so recovery
traffic is never starved. Volumes: `PRIVATE` (baseline), `REMOVABLE`
(`F_REMOVABLE`, permission `REMOVABLE_STORAGE`; microSD on 1.85B once a driver
exists). Card removal makes the volume UNAVAILABLE and fails its open files with
`REP_ERR_UNAVAILABLE`. USB storage mode unloads applications first (existing).

**Storage v1.0 (IMPLEMENTED, EXPERIMENTAL; verified on host only).** The first
real ABI 4 service and the first worker outside the executor
(`include/rep/rep4_storage.h`, `components/roundie_elf/storage4.c`). It is a
subset of the above, chosen to prove the §8.2 contracts before the full file API:

- Calls: `read(name, offset, length)`, `write(name, data, length)`
  (whole-file replace), `remove(name)`, `cancel(operation)` and, after a
  read's completion, `result(operation, offset, buffer, capacity)`. Names are
  flat, 1-31 bytes of `[A-Za-z0-9._-]`, not starting with `.`; at most 4096
  bytes per read or write. `open`/`close`/`list`, directories and the
  `REMOVABLE` volume are later minors.
- Contracts: every argument is checked at the call (`REP_ERR_INVALID`, nothing
  submitted); the name and the written bytes are copied, so the buffers may be
  callback locals (§10.1, checked with `roundie_elf_app_range`). One operation
  per call; its completion carries `rep_storage_completion_t {bytes,
  file_size}`. A read's data stays with the service until the handle is closed
  or the instance stops (the release hook); write and remove keep nothing.
- Queue: 4 job slots of the service (`ROUNDIE_ELF_STORAGE4_JOBS`), separate
  from io_worker's USB line queue; a full queue answers `REP_ERR_BUSY`.
  io_worker runs one job per loop pass, back to back while jobs are queued,
  with `roundie_io_*` VFS calls of at most 4 KiB (so a park for light sleep
  waits for at most one call). The desktop runs them on its frame thread.
- Files: `/storage/app-data/<package id>/<name>` (`dev-elf` for development
  ELF runs). A write goes to `.t.<name>`, is fsynced and renamed over the old
  file; a cancellation is honoured up to that point. Quota per application:
  `CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES` (placeholder 64 KiB) and
  `CONFIG_ROUNDIE_REP4_STORAGE_FILES` (placeholder 16); a write that would
  exceed either completes with `REP_ERR_LIMIT` and changes nothing.
- Stop (§8.3): queued and running writes and removes not cancelled before
  STOP still run on their copies after the instance ended; reads are dropped;
  a job cancelled before STOP stays cancelled. `write` and `remove` called in
  `on_stop` or `on_destroy` are accepted detached (handle 0, `REP_OK`; reads
  `REP_ERR_STOPPING`). The worker frees every copy; nothing is delivered. No
  job reads application memory, so the service never holds an instance (§8.4
  step 6). Pending jobs keep the runtime busy (`storage`).
- Verified on host (`tests/test_elf.c`, real files in a temporary directory):
  argument and pointer checks, the undeclared service refused, copy-in,
  write/read back in two parts into the callback stack, absent files, FIFO
  order, cancellation before the worker started, the file and byte quotas
  (built with 4 files and 10000 bytes), STOP with a full queue (the writes
  accepted before STOP written, the cancelled one not, the read dropped, every
  copy freed under LeakSanitizer), writes and a remove from `on_stop` and
  `on_destroy` run after unload and read back by the next instance queued
  behind them, no storage bound, and 200 stop races against a worker thread
  under ASan. Mutation-checked.
- Pending: power-loss atomicity and the 4 KiB call latency on LittleFS on both
  boards (§12.12 experiment below), card removal, `open`/`list`, RPK2
  permissions (F6).
- Pending experiment: on both boards, write 4 KiB files in a loop while
  cutting power at random points (20 cuts); accept when every file reads back
  as the old or the new contents and no `.t.` file survives the next write.
  Measure the time from submission to completion and io_worker's park latency
  while a 4 KiB write runs; accept when the park stays within
  `ROUNDIE_IO_PARK_TIMEOUT_US`.

### 12.13 `settings`, `random`

`settings`: read-only domain written by Manager (E3), state with change events.
`random` 1.0 (IMPLEMENTED, E1, 2026-12-29; `rep4_random.h`): `fill(buffer,
length)` (1..4096 bytes) and `uniform(min, max, &out)` (both ends included,
rejection sampling, no modulo bias). Source: `esp_fill_random` on the device,
`getrandom` on the desktop. Not for cryptography: with Wi-Fi off the ESP32-S3
generator has no RF entropy, and the SAR ADC source
(`bootloader_random_enable`) is not used because it conflicts with I2S and the
ADC. The entropy of the source is not measured.

### 12.14 `network`, `http`, `media`

- `media`: one decoded stream as a session; it is a client of the audio arbiter
  at `FOREGROUND_APP` priority, so an application cannot hold both a media
  session and an `audio_out` stream.

`network` and `http` are detailed below. **Status: design accepted (user
decision, 2026-12-30): HTTPS only, the policies below, before the ABI 4
freeze. N0 passes ([n0-wifi-memory.md](n0-wifi-memory.md)) and N1 (the radio,
no application interface) is implemented; N2 to N5 are not. Numbers marked
proposed are not yet measured.**

#### 12.14.1 Scope of 1.0

In: Wi-Fi station, HTTPS `GET` and `POST`, connectivity state, credentials set
from Roundie Manager, time from SNTP when the clock is unknown.

Out, each addable later as a minor or a new service: plain `http://`, sockets,
servers, WebSocket, streaming bodies, application-provided certificates or
client certificates, self-signed servers, Wi-Fi scan or SSID visible to
applications, the connectivity lease, SoftAP or BLE provisioning, enterprise
Wi-Fi, captive portals, BLE.

#### 12.14.2 `network` 1.0 (state only)

`get_state` and a change subscription. State: `NO_CONFIG`, `IDLE` (configured,
radio off), `CONNECTING`, `ONLINE`, `FAILED`; a failure reason and a signal
level 0..4. No SSID, MAC or address. `IDLE` is normal: submitting a request
connects. The lease of the first draft moves to a later minor.

#### 12.14.3 `http` 1.0

```text
submit(instance, request, &operation)
cancel(instance, operation)
read(instance, operation, offset, buffer, capacity, &bytes)   after completion
core->handle_close(operation)                                 frees the response
```

| Request field | Limit (proposed) |
|---|---|
| method | `GET`, `POST` |
| URL, `https://` only | 512 B |
| extra headers (`Name: value` lines; `Host`, `Content-Length`, `Connection`, `Transfer-Encoding` refused) | 1 KiB |
| body (`POST`) | 4 KiB |
| timeout, whole operation including connect | default 15 s, max 30 s |

Completion is delivered exactly once with the HTTP status, the body length and
a reason: none, no configuration, no network, time unknown, DNS, connect,
certificate, timeout, response too large, redirect refused. Any HTTP status is
a successful operation. Redirects: at most 3, `https` only; extra headers are
dropped when the host changes. Response headers are not exposed in 1.0.

Per instance: one operation in flight (a second one gets `REP_ERR_BUSY`), a
response of at most 64 KiB held in PSRAM under its own limit (not the core
heap quota; a larger response fails and keeps nothing). Across the system: one
worker, so one request at a time.

#### 12.14.4 Permission and user control

`NETWORK` permission (§7.2), shown by Manager at install. One global Wi-Fi
switch in Quick Settings; while off, `http` and `network` report
`DISABLED_GLOBALLY` and a running request completes as no network. No
per-application switch and no domain allowlist in 1.0: the applications are
trusted native code (§7.1).

#### 12.14.5 Radio policy

On demand. The radio is off until a request (or a time sync) needs it, and is
stopped and de-initialised 10 s after the last one, which also returns the
driver's buffers. Modem sleep (`WIFI_PS_MIN_MODEM`) while connected. A
failed connection is not retried until the next request.

As built (N1, `components/roundie_network`): the worker task and the Wi-Fi
driver exist only while somebody wants the network. The stored networks are
tried in order, each for at most 15 s; a missing access point or a refused
password ends a turn within seconds, so the list is tried again until the
attempt has lasted 15 s. Then the state is `FAILED` until a new request, a
changed list or the switch turned off and on. A connection lost while wanted
starts a new attempt from the first network. A user that leaves before
the connection is made stops the radio at once.

A radio session leaves some allocations for good: the network interface and
the event loop, which ESP-IDF cannot remove (about 8 KB), and one-time locks of
the driver (about 0.6 KB). Made during the first session they split the largest
internal block (127 -> 82 KB until restart, measured on `4a5184c`). So when the
switch is on and a network is stored, they are made at boot, by creating the
interface and initialising and removing the driver without starting the radio.
The same happens when the first network is added later; that one time the
largest block may stay smaller until the restart. With the switch off or no
network at boot, nothing is created, and switching on later has the same
one-time effect on the first session. The `tcpip` and event task stacks stay
internal: ESP-IDF offers no setting to place them in PSRAM.

#### 12.14.6 Credentials

Up to 4 networks (WPA2 or WPA3 Personal, or open), written by Roundie Manager
over USB and kept in NVS (until N2, by the development command `RN1`,
`tools/roundie_network.py`). Write-only: the device reports SSIDs, never a
password, and logs neither passwords nor URLs or headers. **NVS is not
encrypted** (no Flash encryption), so anyone with the device and a USB cable
can read the passwords from Flash. The package protocol Manager uses today
exists only in development builds (`ROUNDIE_DEV_PACKAGES`); production
provisioning stays open until that transport is decided.

#### 12.14.7 TLS and time

ESP-IDF certificate bundle, "most common" subset (about 38 roots); it is
updated only with the firmware. Server name and chain are always verified;
there is no switch to skip it. `CONFIG_MBEDTLS_HAVE_TIME_DATE` must be turned
on: it is off by default in IDF 6.1, and certificate validity dates are then
ignored. Without a trusted clock (1.75C after power loss) the system first
syncs by SNTP; if that fails the request ends with "time unknown". SNTP is not
authenticated: an attacker on the same network could move the clock, which
weakens expiry checks only.

#### 12.14.8 Lifecycle and power

A request is in one of three hands: its instance's (normal), the system's
(**DETACHED**: the worker finishes it on the system's copies and delivers
nothing) or nobody's (ended). For `http`, DETACHED is **best effort**: unlike
an accepted storage write (§8.3), which sleep and OTA wait for, it is aborted
by any event below that stops the network.

| Event | `GET` | `POST` accepted before it | Radio |
|---|---|---|---|
| `cancel` | CANCEL_REQUESTED, completes as cancelled | the same; the body may already have left | unchanged |
| handle closed (§8.2.1) | cancelled: a read has nothing left to deliver | DETACHED, keeps its own deadline | unchanged |
| SUSPEND | runs; completion held | runs; completion held | unchanged |
| STOP, instance end | cancelled (the same rule) | DETACHED, keeps its own deadline | unchanged |
| screen off | runs | runs | unchanged |
| last user gone | - | - | off after the 10 s linger (§12.14.5) |
| Wi-Fi switched off by the user | ends as no network | aborted | stopped at once, no linger |
| light sleep, OTA, USB storage mode, restart | aborted | aborted | stopped before the transition goes on |
| Safe Mode | the network never starts | | |

- **Instance end never waits for the radio** (§8.4 step 6). The instance owns
  no radio state: its requests hold leases of the network service, and a
  DETACHED `POST` keeps its lease until it ends.
- A request never blocks an explicit sleep. A blocker cancels with its own
  reason, never as a timeout.
- Sleep, OTA and restart go on only after the service reports the radio off. A
  stop that does not finish by its step's deadline aborts a sleep, refuses an
  OTA, and lets a restart go on (a timeout is never "off").

**Deadlines.** The outermost operation creates one absolute monotonic deadline
(submit time plus the request's timeout; for a system user its own). Queue
wait, radio start, association, DHCP, SNTP, DNS, TCP, TLS and the body all get
that same deadline and none adds a total of its own.

- A lease is taken with a deadline and ends with exactly one outcome: online,
  failed (reason), cancelled or expired. Each lease expires on its own; a
  connection attempt is bounded by the latest deadline among live leases.
- With several stored networks, a network's turn is a share of the remaining
  time with a floor, and the rotation starts at the last network that worked
  and resumes where the previous attempt stopped, so a short deadline cannot
  keep a later network from ever being tried.
- Cancellation flows down (STOP, switch, sleep, OTA -> request -> lease).
  Completion flows up only after the lower layer stopped touching the buffers.

**Memory tests** compare samples only in a quiescent system: radio off and no
DETACHED request, waited for with a bound. Not reaching it fails the test with
a reason of its own. DETACHED requests are checked separately after they end.

#### 12.14.9 Memory

Configuration (`sdkconfig.rep.defaults`): Wi-Fi and lwIP with their
zero-initialised data in PSRAM, 4 static RX buffers, no AMPDU, fewer TX
buffers, no SoftAP, enterprise Wi-Fi or IPv6, Wi-Fi IRAM options off. TLS
memory options (buffers in PSRAM, dynamic) are set; the rest arrives with N4.

Measured on the 1.85B with a spike that had this configuration and TLS, before
audio on demand and before N1 ([memory-series.md](memory-series.md)): lowest
free internal heap `boot_min` 96 140 B (`rep` with REP4 and HTTPS), 115 872 B
(`rep-nodev` idle with HTTPS), against the 65 536 B floor. Audio on demand
(`9316af1`) since adds about 14 KB of idle free memory; not measured together
with Wi-Fi.

N1 adds 18 008 B of static DIRAM to the `rep` build (131 842 -> 149 850 B,
linker map, the radio used or not), about 9 KB of heap when a network is
stored, and 491 KB of image (1 319 920 -> 1 810 864 B, slot 3.5 MiB). The driver's buffers and the
4 KB worker stack are held only while the radio runs. Not yet measured on a
board.

Where the static part is (linker map, rounded):

| Part | Bytes | Can it move? |
|---|---|---|
| IRAM code: `libphy` 5.1 K, `libpp` 1.2 K, SPI and `periph_ctrl` 1.2 K, timers, adapter and others 1.4 K | 8.9 K | no option left: the Wi-Fi IRAM options are already off; the rest is fixed by the precompiled libraries and ESP-IDF |
| initialised data: `libphy` 3.3 K (2.0 K of it debug strings), `libpp` 2.6 K, `libnet80211` 0.9 K, others 0.9 K | 7.7 K | `.data` cannot live in PSRAM; only a linker override of the vendor's debug strings would move them (not done, needs a board test) |
| zero-initialised data | 1.2 K | 0.4 K, our network list, is now in PSRAM |

None of it can be allocated on demand: it is linked into the image. Only an
image without Wi-Fi gets it back.

**REP4 `memory stable across cycles`** (limit 2 048 B between the starts of
ten instances; unchanged). The spike failed it because the radio was on in
some cycles only. The production service meets it by construction:

- the suite makes no request, so the radio never starts during it; the
  interface exists from boot when a network is stored, not mid-suite;
- for applications that do use the network (N4): an instance's end never waits
  for the radio (§12.14.8), and memory tests compare samples only with the
  radio off and no DETACHED request.

#### 12.14.10 Energy (estimate, not measured)

Wi-Fi transmit peaks are 283–340 mA (ESP32-S3 datasheet, chip level);
receive is assumed to be about 100 mA. One request with a 2–4 s connect and
the 10 s linger is then of the order of 0.2–0.4 mAh; one per minute would be
10–25 mAh/h on the 600 mAh cell of the 1.85B. There is no current meter, so
this stays PENDING.

#### 12.14.11 Implementation slices

Each slice: unit tests once and one short smoke.

| # | Slice | Done when |
|---|---|---|
| N0 | Measurement spike on the 1.85B, not merged: the configuration above, connect, one verified HTTPS `GET` | Internal minimum ≥ 64 KiB with the REP4 suite and a request at the same time; image size recorded. **If it fails, stop and return to the user.** |
| N1 | `rep_network`: credential store, on-demand connect state machine (host-testable), global switch, USB command | connects, loses the access point, reconnects on the next request, radio off when idle |
| N2 | Manager: Wi-Fi page | a network added from Manager works |
| N3 | SNTP into `roundie_time`, certificate dates on | request succeeds starting from an unknown clock |
| N4 | `network` 1.0 and `http` 1.0, SDK headers, desktop fake transport | host tests for limits, cancel, STOP; on the board a good request, a bad certificate, a timeout |
| N5 | Sample application fetching a short text | runs on the 1.85B from Manager |

1.75C: BLOCKED (no board verification).

## 13. Concurrency model (SPECIFIED)

- **Context.** All ABI functions run on the Application Executor, only inside a
  callback of the current instance (V5). Calls from other contexts are refused.
  No ABI function is callable from an ISR. Applications create no tasks.
- **Reentrancy.** Callbacks never nest (`manager.c:998`). ABI functions never
  call application code. An ABI function may be called from any callback,
  including `on_stop` and `on_destroy`, subject to §8.3.
- **Callback budget.** A callback runs to completion within
  `limits.callback_budget_us`, including time spent in ABI functions. Today
  the 100 ms budget only logs a warning (`manager.c:743-745`); the only hard
  limit is the 10 s task watchdog, which restarts the device. SPECIFIED: after
  a measured number of consecutive overruns the system stops the instance with
  a reason the user can see; the watchdog remains the last resort.
- **Blocking.** ABI functions never wait for the GUI, a bus (I²C, SPI, SDMMC,
  I²S), Flash, NVS, LittleFS/VFS, the network or a lower-priority task. Only
  `io_worker` touches `/storage`; quota, listings and capacity are served to
  the executor from RAM caches it maintains (the LittleFS mutex is held
  58–80 ms per 4 KiB chunk by `io_worker`, roadmap E0). An ABI function may
  take (a) a spinlock for a few microseconds, with no I/O, logging, allocation
  or bulk copy, or (b) one service mutex whose holders all run at or above
  the executor's priority and hold it at most 1 ms, taken with a timeout that
  maps to `REP_ERR_BUSY`. Lock order: service mutex, then spinlock; nothing is
  taken under a spinlock. (Today audio stream calls may wait up to 50 ms for
  `stream_mutex`, `audio.c:86, 443`; aligning that is part of E4c.)
  **PENDING:** maximum ABI call duration measured per service (criterion:
  below 1 ms at the 99.9th percentile under E0 load).
- **Lifecycle waits.** Teardown waits (GUI acknowledgement, audio release,
  worker acknowledgement) are listed in §8.4, bounded, and run under the task
  watchdog. No system task waits on the executor while holding a lock the
  executor can request.
- **Shared rings.** Each ring (audio out, audio in, motion batch) has exactly
  one producer and one consumer; its memory is freed by the system only after
  both have acknowledged. Flags shared with the audio task are atomics (today
  `open`, `closing` and `drain` are read without the lock, `audio.c:215, 280,
  286`).
- **Sleep.** In ABI 4 no application stays loaded across light sleep (V11). No
  timer, frame or operation crosses a sleep; `SLEEP_INHIBIT` stays off. Keeping
  applications loaded across sleep needs a recorded decision, because it would
  close a wait cycle: system_worker → GUI parked ← executor transition ←
  system_worker.
- **Atomicity.** Each call is atomic for its own service. There is no
  cross-service transaction; timestamps let applications correlate.
- **Lock order and arbitration graph (acyclic).** Application-facing services →
  arbiters (audio path, GUI command queue, network, storage queue) →
  PowerManager. A component never calls upward while holding a lock.
  PowerManager learns "busy" from published flags (as audio busy today, V11),
  not by locking an arbiter; arbiters learn power transitions from events.
  `media` depends on the audio arbiter; `draw` on `ui`; `deadline` on the audio
  arbiter and PowerManager; `http` on `network`; nothing depends back.
- **Priority.** Executor, GUI and worker priorities are measured choices
  (`61cfddc`: GUI 3 on CPU0, executor 2 on CPU1, `io_worker` 1,
  `system_worker` 4, audio 4); ABI semantics do not depend on them. Completion
  latency is not guaranteed while an application saturates the CPU.

## 14. Scenario check

| Scenario | Services | Outcome |
|---|---|---|
| Music player | `media` or `audio_out`, `storage`, `display`, `input` | Plays while the screen is off (audio busy refuses explicit-free sleep; screen-off keeps apps running). **Stops when the user leaves the app**: one ELF, no background execution. Continuing playback would need a system-owned media session after unload, an additive `media` feature; user decision (§18). |
| Dictaphone | `audio_in`, `storage`, `power` lease | 16 kHz mono = 32 kB/s against 83–98 KiB/s measured `io_worker` writes (roadmap E0 §14): feasible with an audio ring that absorbs write stalls; ring size is a descriptor value. Indicator shown. Recording with the screen off needs no lease today (no automatic sleep). |
| Watch face application | `time`, `display`, `power` | Minute events, `EMISSIVE` hint, battery state; no lease needed. |
| 2D game | `draw`, `input`, `audio_out`, `ui` | Pacing by `FRAME_DONE`; moves coalesced; down/up never lost; sound by `audio_out`. Frame budget PENDING (E6). |
| Network application | `http`, `network`, `ui` | Request operation with cancel; network demand implicit; completion exactly once; EXIT detaches the request and the worker frees its buffers. |
| Motion logger | `motion`, `storage`, `power` lease | `read_batch` (not in `motion` 1.0; 1.0 gives the latest sample per event, coalesced) plus file writes; with automatic sleep in future, needs `SLEEP_INHIBIT` or sensor FIFO wake (PENDING E5). |
| Screen-off application | `display` state, timers | Keeps running; timers keep firing; explicit sleep ends it (V11). |

Concurrent use found no cycle: game + alarm (alarm preempts `audio_out`, game
gets `REVOKED`), dictaphone + alarm at another rate (input revoked), network
app + EXIT during a request (detached), storage write + USB storage mode
(application unloaded first, detached writes complete before the restart that
`io_worker_park` waits for, `power_manager.c:179`).

## 15. Implementation map (system side only, not ABI)

| Function | 1.85B | 1.75C |
|---|---|---|
| Display | ST77916 LCD 360 × 360, PWM backlight | CO5300 AMOLED 466 × 466 (scaled), DCS brightness, `EMISSIVE` |
| Pointer | CST816S | CST9217 |
| Speaker | ES8311, PA GPIO9 | ES8311, PA GPIO46 |
| Microphones | ES7210, no driver | ES7210, no driver |
| Motion | QMI8658 polled by the `motion` sampler task (`qmi8658.c`); INT via R51 to GPIO8 unverified, unused | QMI8658, same driver, rotated axis map (assumption); INT line disputed, unused |
| Battery | BQ27220: percent, voltage, current, temperature | AXP2101: percent, voltage, charging |
| Time persistence | PCF85063 | none |
| Removable storage | microSD (SDMMC), no driver | none in the audit |
| Application buttons | none | none (PWR on GPIO3 PENDING) |

## 16. Conformance tests

| # | Test | Kind | Status |
|---|---|---|---|
| T1 | Layout of every data struct identical on xtensa-esp32s3 (gcc), riscv32 ilp32 and ilp32f (gcc), x86-64 and i386 (gcc), AArch64, Armv7E-M and RV32 (clang); native tables match per pointer width | compile-only, `tests/abi4/check_abi4_layout.py` | **VERIFIED** for `include/rep/rep4.h`, `include/rep/rep4_storage.h`, `include/rep/rep4_power.h` (minor 1), `include/rep/rep4_display.h` and `include/rep/rep4_motion.h` (8/8 targets; a mutation with a misplaced `uint64_t` fails on all targets; a wrong golden offset of the storage table, of `rep_power_battery_t.sampled_us`, or of `rep_display_state_t.flags`, fails on all 8) |
| T2 | Header matrix C11/C17/C23, C++17/C++20 with gcc, clang, g++, clang++, `-Wall -Wextra -pedantic -Werror` | compile-only, same script | **VERIFIED** for `include/rep/rep4.h`, `rep4_storage.h` and `rep4_power.h` (10/10; the service headers included first, so each compiles on its own); `REP4_MANIFEST` emits byte-identical `.rep.abi` from C11/C23 and C++17/C++20 on Xtensa and host compilers; a C++ application built with `sdk/cmake/Rep4App.cmake` is accepted as ABI 4 with 0 imports (`sdk_cpp_app`, which caught the hidden entry point fixed in `fcea665`) |
| T3 | Every public ABI 4 header added to T1/T2, with a golden layout manifest diffed in CI | compile-only | **VERIFIED** for the seven public ABI 4 headers, `rep4.h`, `rep4_storage.h`, `rep4_power.h`, `rep4_display.h`, `rep4_motion.h`, `rep4_audio_out.h` and `rep4_audio_in.h` (golden `EXPECTED_DATA` and pointer-width table offsets in `check_abi4_layout.py`, run by `tests/test_abi4_layout.py`; the storage completion and table, and the power reading, event and table, the lease end and the display info, state, event and table were added 2026-12-09, the motion info, sample, event and table with `motion` 1.0). A later service header joins the probe and the golden manifest in the commit that adds it |
| T4 | Struct extension: smaller, larger (zero tail), larger (non-zero tail), non-zero reserved, unknown input flags | host unit test | **VERIFIED** for the size rules (`tests/test_rep4_struct.c`, `rep4_struct.c`); reserved fields and input flags are per-call checks, with the core v1 runtime |
| T5 | Loader: ABI 4 ELF with any undefined symbol refused; ABI 4 metadata refused by firmware without ABI 4 (not routed to v3); v1–v3 example apps unchanged | host + target | **VERIFIED on host and by target compilation** (`tests/test_abi4_loader.py`, `tests/test_rep4_manifest.c`): `examples/rep4_probe_elf` built with Xtensa GCC 15.2.0 is accepted with 0 imports and `__udivdi3` linked in; variants with a firmware import, an ABI 3 table import, ABI 5 metadata and a manifest without core are refused, by the Xtensa and the x86-64 validator; the validator of `dce62ad` refuses the probe (`ABI-metadata`); v1–v3 host suites unchanged. The manager now loads ABI 4 through the core v1 runtime (`tests/test_elf.c`, `abi4_runtime_tests`, with the probe's real manifest and a patched REQUIRED declaration). The diagnostic application `examples/rep4_diag_elf` (public SDK only, docs/rep4-diag.md) builds for Xtensa with 0 imports (7 ELFs) and passes all 33 checks on the desktop (`test_rep4_diagnostics_pass_and_reclaim`, ASan/UBSan) and on the 1.85B (10 of 10 launches on 0.3.104, 2026-12-09, docs/rep4-diag.md). 1.75C: BLOCKED, no board. Running v1–v3 examples on the boards: PENDING (F7) |
| T6 | Handles: stale after close, after revoke, after instance restart; forged values; idempotent release; generation retirement | host unit test | **VERIFIED** for the handle table (`tests/test_rep4_handles.c`: every single-bit forgery, 2·10⁶ random values, a full 2²⁰-generation cycle without a repeat, then retirement) |
| T7 | Teardown order and linearization: completion vs STOP race, cancel vs complete, revoke during a callback, detached write finishing after unload | host (fake workers) + target | PARTIAL: the §8.4 order for core resources is VERIFIED on host (`tests/test_elf.c`: handles closed with `REP_ERR_STOPPING` before `on_stop`, no new resource in `on_stop`, `on_destroy` after a failed `init`, SDK memory reclaimed, the table refusing the unloaded instance, mutation-checked). Operations (§8.2.1) and step 6 VERIFIED on host with fake workers (`tests/test_rep4_core.c`: cancel vs complete, close vs complete, completion before and after STOP, detached completion after the next instance began, suspend holding a completion, admission limits; `tests/test_elf.c`: results freed exactly once by the worker or the release hook, T_ack wait, UNLOAD_BLOCKED quarantine and late release, 300 rounds of a worker thread against delivery, STOP and unload; mutation-checked). The storage service (§12.12) adds a real worker on its own thread: copies freed exactly once, detached jobs refused and freed after STOP, 200 stop races (host); a read is DONE before its completion is published, so result() and a close right after delivery neither fail nor leak the job slot (deterministic interleaving in `tests/test_elf.c`, fails on the previous order; `c4ab620`). End to end on the desktop: the diagnostic application leaves allocations, timers and a storage write open; after 5 SUSPEND/RESUME cycles, STOP and UNLOAD, acquired = released + reclaimed, no allocation remains and RESOURCES equals the pre-START report. On the 1.85B (2026-12-09): 10 launches with 5 SUSPEND/RESUME cycles each and 51 STOP/UNLOAD at random times, many with 5–7 storage operations open; every time acquired = released + reclaimed, `alloc=0` and the memory snapshots after unload identical. Pending: revoke during a callback; 1.75C BLOCKED (no board). Detached operations (§8.3, 2026-12-09): the contradiction found in the review is resolved by implementing them. Host: writes accepted before STOP run after it, a write cancelled before STOP does not, a queued read is dropped; `write`/`remove` from `on_stop` and `on_destroy` run after unload from the system's copies and the next instance, queued behind them, reads the saved state; `op_begin`/`should_stop` for detached, cancelled-then-detached and begun ops; pending storage jobs keep the runtime busy (`tests/test_rep4_core.c`, `tests/test_elf.c`, `tests/test_elf_development.c`; 10 mutants, 8 killed, the manager's STOPPING/UNLOADING guard surviving because the core's phase check also refuses, and the detached-read skip surviving because a skipped read has no observable effect but the saved I/O). On the 1.85B (0.3.109–0.3.110): the diagnostic application's `on_stop` write returns handle 0, is logged `Detached write …/saved.bin: 0` after the unload, and the next launch reads back the previous value (6 cycles, values chained 3→9); faults 2–4 restart without `on_stop`, and a failed start (fault 5) runs it |
| T8 | Event classes: FIFO overflow drops only stream events; completions and terminal notices exactly once; order by sequence | host | VERIFIED on host (`tests/test_rep4_events.c`, c11 and c2x, ASan/UBSan, mutation-checked); wired for core timers and verified through the manager on host (delivery, `F_GAP` after resume, events cleared at STOP). State-record starvation under overload found by the diagnostic flood (78 of ~120 periods) and fixed with a bounded wait (§9.3, `9af66f3`, `101cbf2`); aged records take at most every second delivery, so 12 sources updating continuously no longer hold back a terminal notice or a stream event (`bf33907`); 10/10 mutants of the aging code killed; on the 1.85B the flood counts every period exactly per timer and no timer starves (10 of 10 runs, 2026-12-09) |
| T9 | No foreign access: workers and GUI never dereference application ranges (instrumented build asserting addresses) | target | SPECIFIED |
| T10 | Lease caps, expiry, user override, low battery | host + device | **VERIFIED on host** (`tests/test_rep4_lease.c`, `tests/test_elf.c`; 53 of 54 mutants killed, 1 equivalent) and **on the 1.85B** for release, user screen-off, DENIED after it and the effect in the display state (3 cycles, 0.3.115); expiry, LOW and CRITICAL on the board PENDING (10 min cap; battery); thresholds PENDING (E0); 1.75C BLOCKED |
| T11 | Call-site checks on Xtensa and RISC-V: `uint64_t` out-parameters and status returns through function pointers between separately compiled objects | target toolchains, executed on board or simulator | PENDING (no RISC-V board) |

## 17. Conditions for freezing ABI 4

| # | Condition | Status |
|---|---|---|
| F1 | Foundation types (§4, §9.1, `core` v1) reviewed and published as headers passing T1–T3 | **MET** for the foundation header (`include/rep/rep4.h`, `dce62ad`; T1–T3 verified). The descriptor extension rule found open in the review (2026-12-09) is closed: the descriptor is input under §4.3 (larger accepted with a zero tail, appended callbacks optional), host-tested and mutation-checked |
| F2 | Loader dispatch table, zero-import validator for ABI 4, negative tests T5 | **MET on host and in target compilation** (T5); board part in F7 |
| F3 | Handle scheme, tombstones and idempotent release (T6) implemented in the runtime | **MET on host**: the manager's core v1 uses the table for timers; stale handles across instances and idempotent close verified through the manager (`tests/test_elf.c`) |
| F4 | Teardown aligned with §8.4, including UNLOAD_BLOCKED and detached operations (T7) | PARTIAL: the §8.4 order, the operation table with cancel/detach/retire and step 6 (holds, T_ack, UNLOAD_BLOCKED quarantine) are implemented and verified on host (T7). The storage service v1 (§12.12) is the first real service on it, verified on host, including the completion-publication race (`c4ab620`); end to end on the desktop through the diagnostic application and on the 1.85B (2026-12-09). T_ack measured on the 1.85B with the development command `RE1 HOLD`: holds released 70 and 150 ms after the unload began delay it by that time (±0.02 ms); holds outliving T_ack = 200 ms end in UNLOAD_BLOCKED and the unload completes on the late release (220, 970, 2970 ms). No production component acquires a hold yet: T_ack is exercised only through `RE1 HOLD`. Detached operations implemented and verified on host and on the 1.85B (T7, 2026-12-09). The hold is kept unextended with no production user (§8.4, assessment). Pending: restart scheduling from UNLOAD_BLOCKED; 1.75C BLOCKED (no board) |
| F5 | Event classes and dispatcher (T8) implemented: reserved terminal records outside the FIFO, wake-on-post, revoked-not-stale handles; suspend no longer discards completions or terminal notices | PARTIAL: dispatcher implemented and T8 verified on host; revoked-not-stale in the handle table (T6); wired into the manager for core timers and operations; wake-on-post and budgeted batching implemented and verified on host (`tests/test_elf.c`: wakes on completion and control, one step delivering every ready event, batches cut by the budget and by a control request, the executor waiting on the wake signal; `tests/test_rep4_core.c`: timer wait hint; mutation-checked). On the desktop the diagnostic flood (3 timers at the minimum period, 25 % of the callback budget busy) counts every period (118 of ~120, 39 coalesced, 0 dropped) after the starvation fix `9af66f3`; ABI 4 queue counters reported in status (`46f45c6`). On the 1.85B (2026-12-09, 10 runs) every period is counted exactly per timer and no timer starves (`flood-no-starvation`): 49 events with 109 expirations, 13 coalesced, 0 dropped, 24 events/s, latency ≤ 40 ms; idle timer latency 71–73 µs. Cause of the board's 24 events/s measured (0.3.106–0.3.108, docs/rep4-diag.md): each budget-exhausting batch is followed by a `vTaskDelay(1)` yield of 14.8 ms (one tick, 37 % of the flood); why one tick lasts 14.8 ms on core 1 is a pending experiment. Pending: 1.75C (BLOCKED, no board); the batch budget and the yield are not yet chosen |
| F6 | RPK2 `requires`/`uses`/`permissions` fields and checks at install and launch | PARTIAL: RPK2 (docs/package-format.md) carries the `.rep.abi` record; staging, installation and launch check it against the ELF and the firmware's services with the same function as the runtime's load check, and the registry lists a package with unmet requirements as INCOMPATIBLE (`ae247dd`) (host: `tests/test_packages.py`, `tests/test_elf.c`; Manager parses RPK2 and refuses ELF sizes the device refuses). Pending: Manager's pre-transfer requirement check (protocol), user consent for runtime permissions (§7.3). On the 1.85B (2026-12-09) RPK2 packages of the diagnostic and fault builds install and launch (3.6–4.0 s per install); 1.75C BLOCKED (no board) |
| F7 | One device run of the EABI gate on both boards with an ABI 4 stopwatch and sound app | PARTIAL: the diagnostic application ran the full procedure on the 1.85B (2026-12-09, docs/rep4-diag.md): checks, lifecycle cycles, reclaim, T_ack and faults 1–6. Faults 2–4 restart and name the application; on 0.3.104 BootGuard then started Safe Mode (`core`). After the decision of §8.5 (block the application), 0.3.105 passed faults 1–6: faults 2–4 start normally, the package is blocked and its launch refused, and removal unblocks it. 0.3.106 and 0.3.108 (block by package id and ELF digest, single-use crash record, RP1 `UNBLOCK`) passed faults 1–6 again: the blocked bit, `UNBLOCK` without reinstallation, CAUSE `active` 0 for the old latch, and the third application fault in a row entering Safe Mode `core` (`app_faults` limit); the boot-time attribution decision is host-tested and mutation-checked (`6a9665e`). 1.75C: BLOCKED, no board. Stopwatch and sound wait for their ABI 4 services |
| F8 | Measured values for §9.5 limits on both boards | PARTIAL: measured on the 1.85B (2026-12-09, docs/rep4-diag.md) with the current defaults (queue 8, 32 operations, 32 handles, 100 ms budget, 50 ms timer minimum, 4 timers, 4 KiB heap; since 2026-12-09 one budget, `CONFIG_ROUNDIE_REP4_CALLBACK_BUDGET_US`, is reported by `limits()`, counted in `over_budget` and the buckets (near = 80 %) and printed in the warning, for every ABI): no limit was exceeded by the diagnostic application, flood latency ≤ 40 ms, T_ack 200 ms bounded the wait as specified. Storage round trips up to 330–420 ms are the quota-step write with 11–14 files in the directory (usage scan about 9.3 ms per file plus slower directory operations; not queueing; docs/rep4-diag.md), which bears on the 16-file limit and the per-write scan. No value is chosen yet; 1.75C BLOCKED (no board). Values may change later; only the fields freeze |

Items F1–F6 change public contracts or the loader, so the freeze waits for them.
Per-service contracts (§12) do **not** need to be final for the freeze: each
service freezes its own major 1 when its stage lands (§3).

## 18. Decisions (user, 2026-12-08)

Accepted, with these qualifications:

1. Zero-import ABI 4 ELFs with run-time `service_get` as the primary access
   path, replacing "imports declare SDK use" for ABI 4. "No imports" means no
   unresolved firmware symbols, not a restriction of toolchain, relocations or
   statically linked libraries (§3.2).
2. No background audio after leaving an application is a limit of the current
   implementation, not of the architecture. A system-owned media session must
   be addable later without breaking ABI 4 (§14: it is an additive `media`
   feature; nothing in the foundation ties audio to the instance lifetime
   except today's service implementation).
3. Consent at install with per-app switches on the device. Service access
   policy is kept distinct from isolation of native code; no sandbox now, and
   the ABI must not preclude one (§7.4).
4. Leases and sessions end at SUSPEND, and the application can reacquire them
   after RESUME (§8.3). Restart remains the forced fallback when teardown
   acknowledgements do not arrive (§8.4).
5. ABI 4 is not frozen before F1–F8 hold (§17).
