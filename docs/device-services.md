# Device services for applications (ABI 4 service catalog)

**Status: proposal for EABI, 2026-12-08. Not an architectural decision yet.**
It defines how applications reach every peripheral of the device through
system services, and the semantics they share. Services are implemented in
stages ([roadmap](roadmap.md)); this document fixes the shape of all of them
before ABI 4 is frozen, so that later stages add tables without changing the
common contract.

Labels used below: **Fact** (source in the repository), **Decision** (already
recorded elsewhere, with a link), **Proposal** (this document, open until
accepted), **Pending** (an experiment with a method and a pass criterion).

## 1. Goals and non-goals

Goals:

- An application can use every peripheral of the device that is useful to
  applications: display, touch, speaker, microphones, motion sensor, battery
  and power state, time, storage (internal and removable), randomness and,
  later, network.
- The interface does not depend on the board. An application learns what the
  device offers (services, feature bits, numeric descriptors), never which
  board it runs on.
- The system arbitrates every shared resource, attributes every resource to
  an application instance, and releases everything automatically on stop.

Non-goals (unchanged architecture, REP §§1.4, 4–10, AGENTS.md):

- No access to buses, registers, GPIO, drivers, LVGL, FreeRTOS or ESP-IDF
  objects. There is no "raw I²C" or "raw framebuffer" service.
- No background execution of an unloaded ELF. Work that must outlive the
  application (deadlines, alarms) is owned by the system.
- No isolation claim. A native ELF is trusted, unisolated code; the symbol
  allowlist and manifest declarations are compatibility and UX controls, not
  memory protection (REP §21.1).

## 2. Facts this design rests on

| Fact | Source |
|---|---|
| Today an application can import `rep_abi_v3` (log, time, allocator, one periodic timer, up to 8 widgets), `rep_storage_v1` (one 512 B blob) and `rep_audio_v1` (one PCM stream). No other device service is exported. | [manager.c](../components/roundie_elf/manager.c) resolver, [validate.c](../components/roundie_elf/validate.c) |
| Touch reaches applications only as widget events; v3 states "no raw touch". | [rep_app_v3.h](../include/rep/rep_app_v3.h) |
| Battery data exists in firmware for both boards, but only watch faces (RWF) receive it. | [roundie_board.h](../components/roundie_board/include/roundie_board.h), [rwf_face_v1.h](../include/rwf/rwf_face_v1.h) |
| Both boards carry an ES7210 microphone ADC on the same I²S clocks as the ES8311 output codec. Neither board has a microphone driver in this repository. | [1.85B audit](hardware-audit.md), [1.75C audit](hardware-audit-1.75c.md) |
| Both boards carry a QMI8658 IMU on the shared I²C bus. No driver exists; interrupt routing is unverified on both. | same audits, roadmap E5 |
| 1.85B has a PCF85063 RTC and a BQ27220 gauge (voltage, current, temperature, capacity). 1.75C has no external RTC and an AXP2101 PMIC that reports no current, temperature or capacity. | audits, 1.75C `board.c` |
| 1.85B documents a microSD slot (SDMMC, no driver). The 1.75C audit lists no card slot. | audits |
| BOOT (GPIO0) is the system power-menu key on both boards. The 1.85B PWR key has no MCU signal; the 1.75C PWR key reaches GPIO3, unused. | audits, [power-manager.md](power-manager.md) |
| The UI coordinate space is 360 × 360 on both boards; 1.75C scales to 466 × 466. | roadmap E2/E6 |
| Screen off keeps LVGL and applications running. | [power-manager.md](power-manager.md) |

**Decisions already recorded** (roadmap EABI): one ABI number (4); modular
service getters; a 64 B event with 24 B of payload; manifest hard
requirements as `(service_id, feature_mask)`; imports verified as the
declaration of SDK use; distinct non-fatal codes for "busy" and "stopping".

## 3. Discovery: services, features, descriptors

Three levels, each answering a different question:

1. **Symbol** — *does this firmware implement the service contract?* The
   application imports `rep_<service>_v<N>`. A firmware that does not know the
   symbol refuses the ELF at install and at launch (existing loader rule; weak
   imports are not used, roadmap EABI). This is the SDK level, not the hardware.
2. **Feature mask** — *what does this device offer now?* `rep_core->service_info()`
   returns the state and feature bits of any service ID, including services the
   application did not import. A getter returns `NULL` when the service has no
   features on this device; the application then runs without it.
3. **Descriptor** — *how much of it?* Each service table has `describe()`,
   which fills a versioned, service-specific struct: ranges, rates, geometry,
   channel counts. Applications use numbers from the descriptor, not constants
   tied to a board.

The manifest lists **hard requirements** `(service_id, feature_mask)`. Manager
compares them with the device before transfer; firmware checks them again at
install and at launch. Anything not listed is optional: the application imports
the getter, checks features at runtime and degrades.

Service state:

| State | Meaning | Example |
|---|---|---|
| `ABSENT` | No hardware or no implementation on this device. Permanent for this boot. | Removable storage on 1.75C |
| `PRESENT` | Usable, subject to arbitration. | Speaker |
| `UNAVAILABLE` | Hardware exists but the system holds it or it failed; `reason` says why. A `SERVICE_STATE` event announces every change. | IMU failed its probe; card removed |

**Board independence rules** (Proposal):

- Coordinates are logical 360 × 360 pixels with the round shape described by
  the display descriptor. Scaling is the system's job.
- Physical quantities use fixed SI-derived integer units: mV, mA, 0.1 °C, mg,
  milli-degrees per second, Hz, percent.
- Board differences in fidelity are feature bits (for example battery current
  exists only where the gauge measures it), never board identifiers.
- No call returns a board name, chip name or pin. System diagnostics keep those.

## 4. Common ABI 4 types (Proposal)

```c
/* Status: every operation returns int32_t. Handles come back through an out
 * parameter, unlike v3 where 0 meant "refused" with no reason. */
#define REP_OK               0
#define REP_ERR_INVALID     (-1)  /* bad argument, pointer outside app memory */
#define REP_ERR_STALE       (-2)  /* handle of another type, owner or generation */
#define REP_ERR_UNSUPPORTED (-3)  /* feature absent on this device */
#define REP_ERR_UNAVAILABLE (-4)  /* present, but held by the system or faulted */
#define REP_ERR_BUSY        (-5)  /* transient: retry later; not an error */
#define REP_ERR_LIMIT       (-6)  /* per-instance quota reached */
#define REP_ERR_STOPPING    (-7)  /* instance is stopping; not an error */
#define REP_ERR_DENIED      (-8)  /* not declared in the manifest or user setting */
#define REP_ERR_NO_MEMORY   (-9)
#define REP_ERR_IO          (-10)

typedef uint32_t rep_handle_t; /* opaque, nonzero, never reused within a boot */

typedef struct {
    uint32_t struct_size;
    uint16_t service;     /* REP_SVC_* */
    uint16_t state;       /* REP_SVC_ABSENT / PRESENT / UNAVAILABLE */
    uint32_t max_version; /* highest table version offered */
    uint32_t features;    /* REP_<SVC>_F_* bits available now */
    uint32_t reason;      /* REP_REASON_* when UNAVAILABLE */
} rep_service_info_t;     /* 20 B */

typedef struct {
    uint16_t service;        /* source service */
    uint16_t kind;           /* service-defined event kind */
    uint32_t flags;          /* REP_EVENT_F_COALESCED, _DROPPED, _FINAL, _GAP */
    rep_handle_t handle;     /* resource the event is about, 0 if none */
    uint32_t revision;       /* source state revision, for "read latest" */
    uint32_t correlation;    /* operation id or gesture id */
    uint32_t payload_length; /* bytes of data[] used, 0..24 */
    uint64_t monotonic_us;   /* when the reported state held */
    uint8_t data[24];        /* fits six int32 (one IMU sample) */
    uint32_t reserved[2];
} rep_event_v4_t;            /* 64 B, 8-byte aligned on Xtensa and x86-64 */
```

Every service table starts with `uint32_t version; uint32_t struct_size;`, is
returned by `rep_<service>_v<N>(uint32_t required_version)`, and takes
`uint32_t instance` as its first argument, as today. Within one getter, a
newer `version` only appends members; an incompatible change is a new getter
name. Layout assertions cover Xtensa and `linux-x64.rep1`, as in the v3 headers.

## 5. Resource and access semantics

### 5.1 Ownership

Every handle belongs to one instance, has a type and a generation, and is
checked on every call (REP §10.2). Each type has a per-instance quota reported
in the service descriptor; exceeding it returns `REP_ERR_LIMIT`.

### 5.2 Access classes

| Class | What the app holds | Arbitration | Examples |
|---|---|---|---|
| **State read** | nothing | none; returns the last system sample with its `monotonic_us`; never bus I/O on the executor | battery, time, display state |
| **Subscription** | handle | shared: the system runs the device for the most demanding subscriber (system included) and decimates per subscriber | motion samples, battery changes, screen state |
| **Session** | handle | exclusive or limited count, priority-based preemption | speaker stream, microphone capture, canvas |
| **Operation** | operation id | queued to a system worker; states per REP §6.4; one completion event | file I/O, HTTP, resource load |
| **Vote** | handle | aggregated by a system policy with caps | keep screen on, brightness, sleep inhibit |

### 5.3 Non-blocking rule

No service function waits for a bus, the GUI, Flash or the network on the
executor. Calls validate, copy and enqueue, or return cached state. Long work
runs in system workers (`io_worker` for `/storage`, decision in roadmap EABI).

### 5.4 Arbitration and preemption (Proposal)

Priorities, highest first:

1. `RECOVERY` — Safe Mode, critical battery handling.
2. `SYSTEM_ALERT` — alarms and deadlines owned by the system (E4).
3. `FOREGROUND_APP` — the running application.
4. `SYSTEM_FEEDBACK` — UI sounds and similar.

Rules:

- A higher priority preempts a lower one at once. Preemption invalidates the
  handle in the system, then posts a `REVOKED` event with a reason. It never
  waits for the application's callback (roadmap E4c).
- An equal or lower priority request while the resource is held returns
  `REP_ERR_BUSY`. With `REP_OPEN_F_NOTIFY` the system posts one `AVAILABLE`
  event when the resource frees, so the application need not poll.
- No implicit queueing of sessions and no resume of a preempted session: the
  application reopens.

### 5.5 Lifecycle binding

| Class | SUSPENDED | STOPPING → UNLOADED |
|---|---|---|
| State read | allowed | `REP_ERR_STOPPING` after STOPPING |
| Subscription | paused, no delivery; on resume one event with `_GAP` | detached |
| Session | per service (table in §6); speaker and microphone are closed with reason `SUSPENDED` | closed; worker acknowledgement awaited before buffers are freed |
| Operation | continues; completion delivered after resume | cancel requested, completion awaited (REP §6.4, §10.4) |
| Vote | withdrawn; restored on resume | withdrawn |

Stop order is REP §10.4. No release depends on application code.

### 5.6 Event delivery and backpressure (Proposal)

One bounded queue per instance, with:

- **Lifecycle** in a separate reserved path (unchanged).
- **Completions** reserve their queue slot when the operation is admitted; if no
  slot is free, admission returns `REP_ERR_BUSY`. A completion is never dropped.
- **State events** coalesce by `(service, kind, handle)`, latest wins, flag
  `_COALESCED`; the application can read the current state by `revision`.
- **Streams** (motion samples, audio levels) keep the newest event and set
  `_DROPPED` with a count in the next event; batch reads come from a system ring.
- **Input**: moves coalesce; down/up/cancel are not coalesced. If the queue
  overflows inside a gesture, the gesture ends as `CANCEL` and its state can be
  read by gesture id (roadmap E2).

## 6. Service catalog

Service IDs are stable numbers; getters carry the table version.

| ID | Getter | Purpose | Class | Suspend behaviour | Stage |
|---|---|---|---|---|---|
| 0x01 | `rep_core_v1` | discovery, log, time, allocator, timers, system info | — | timers paused | EABI |
| 0x02 | `rep_ui_v1` | widget UI (v3 widgets + round widgets) | session (view) | view hidden | EABI; E2 extends |
| 0x03 | `rep_display_v1` | geometry, screen state, brightness and keep-on votes | state, subscription, vote | votes withdrawn | EABI (state); votes later |
| 0x04 | `rep_input_v1` | raw pointer in the app view, gestures, buttons | subscription | paused | E2 |
| 0x05 | `rep_draw_v1` | canvas and package resources | session, operation | frames refused | E6 |
| 0x06 | `rep_audio_out_v1` | PCM playback, end reason, arbitration | session | closed | EABI (v3 contract + state); E4c arbitration |
| 0x07 | `rep_audio_in_v1` | microphone capture | session | closed | new stage, after E4c |
| 0x08 | `rep_motion_v1` | accelerometer, gyroscope, derived motion | subscription | paused | E5 |
| 0x09 | `rep_power_v1` | battery and supply state, sleep inhibit vote | state, subscription, vote | votes withdrawn | EABI (state); vote open |
| 0x0A | `rep_time_v1` | wall time read and change events | state, subscription | paused | EABI |
| 0x0B | `rep_deadline_v1` | system-owned deadlines that outlive the app | operation (system-owned) | unaffected | E4a/b |
| 0x0C | `rep_storage_v2` | blob + private files + removable volume | operation | continues | EABI (blob, app-data); files later |
| 0x0D | `rep_settings_v1` | settings domain written by Manager | state, subscription | paused | E3 |
| 0x0E | `rep_random_v1` | random bytes and ranges | call | — | E1 |
| 0x0F | `rep_network_v1` | Wi-Fi connectivity demand and state | vote, subscription | demand withdrawn | E7a |
| 0x10 | `rep_http_v1` | HTTPS requests | operation | continues | E7c |
| 0x11 | `rep_media_v1` | decoded stream playback | session | closed | E8 |

IDs 0x12–0xFF are reserved for later services. Hardware that neither board has
(vibration motor, heart-rate sensor, GNSS, rotary input) gets no ID until a
board offers it; adding one is a new getter and does not change §§3–5.

Not offered to applications, by decision of this proposal: the expansion
connector, UART, GPIO, USB (system-owned: MSC, recovery), OTA, BootGuard and
raw partitions.

### 6.1 `core` (0x01)

- `service_info(service, out)` — §3.
- `system_info(out)` — firmware version string, ABI, SDK level, locale tag
  (BCP 47, UTF-8), 24-hour preference, unit system. No board identity.
- `log`, `monotonic_us`, `alloc`, `release` — as v3, with status codes.
- `timer_start(period_ms, flags, out_handle)`, `timer_cancel` — one-shot and
  periodic; quota in the descriptor (v3 allows one periodic timer).

### 6.2 `ui` (0x02)

The v3 widget contract and round widgets, rebased on ABI 4 status codes and
events; E2 adds the progress ring and press/hold/cancel on widgets. Coalescing
of `ui_update` per widget and property is a recorded decision (roadmap, P2).

### 6.3 `display` (0x03)

Descriptor: logical width and height (360), shape (`ROUND`), radius of the
visible circle, recommended safe inset for touch targets, pixel format for
`draw` (`RGB565`), and the hint `EMISSIVE` (black costs less power and long
static content should move). Features: `F_BRIGHTNESS_VOTE`, `F_KEEP_ON_VOTE`,
`F_EMISSIVE`.

- `state(out)` — `ON`, `DIMMED`, `OFF`; events on change. Applications lower
  their rates while `OFF` instead of being suspended (fact: screen off keeps
  apps running).
- `vote_keep_on(out_handle)`, `vote_brightness(percent, out_handle)`,
  `vote_release(handle)` — foreground only, capped by system policy (maximum
  duration, maximum brightness on battery), withdrawn on suspend and stop. The
  user's own brightness setting and the power menu always win.

### 6.4 `input` (0x04)

- `subscribe(flags, out_handle)` — pointer events inside the application's
  view in logical coordinates: `DOWN`, `MOVE` (coalesced), `UP`, `CANCEL`,
  with a gesture id; gesture events `SWIPE`, `LONG_PRESS`. Edge gestures used
  for system navigation are reserved: when the system takes a gesture, the
  application receives `CANCEL`.
- `gesture_state(id, out)` — final state after an overflow.
- Features: `F_POINTER` (one pointer), `F_BUTTONS` with a button count in the
  descriptor. Today the count is 0 on both boards: BOOT is the system key, the
  1.85B PWR key has no MCU signal and the 1.75C PWR line is unused (Pending).

### 6.5 `draw` (0x05)

A canvas is a widget-sized region inside the view, backed by frames the
application fills in SDK-allocated memory.

- `canvas_create(rect, format, frames, out_handle)` — at most the frame count
  in the descriptor (1 or 2).
- `frame_acquire(handle, out_frame)` / `frame_submit(handle, frame, dirty_rect)`
  — a submitted frame belongs to the system until `FRAME_DONE`; a second
  submit while one is pending returns `REP_ERR_BUSY`.
- `resource_load(package_index, out_operation)` — package images (I4/I8 with a
  palette, roadmap E6) prepared by a worker; completion carries a resource
  handle usable by the canvas.
- The system scales frames for panels larger than the logical space. Budgets
  (PSRAM, frame time) come from E6 measurements.

### 6.6 `audio_out` (0x06)

The v3 PCM contract (non-blocking `write`, ring, drain, system volume cap),
plus: state events `STARTED`, `UNDERRUN`, `DRAINED`, `REVOKED(reason)`, the
end reason readable after close, and priority arbitration (§5.4, E4c).
Descriptor: sample-rate mask, channel count, ring size.

### 6.7 `audio_in` (0x07)

- `open(sample_rate, channels, flags, out_handle)` — one capture session.
  16-bit signed PCM; `read(handle, buffer, capacity)` copies what the system
  ring holds and never blocks; `LEVEL` events (optional, coalesced) carry RMS
  and peak for metering without copying samples.
- Requires a manifest declaration; otherwise `REP_ERR_DENIED`. A system
  setting can disable microphones for all applications. While capture is
  active, the system shows a recording indicator outside the application's
  control. This is a contract and UX control, not isolation (§1).
- **Shared clocks.** Output and input share MCLK, BCLK and LRCK on both boards
  (fact, audits). Simultaneous playback and capture therefore need the same
  sample rate. `F_DUPLEX` is set only after the experiment below; without it,
  opening capture while playback runs returns `REP_ERR_BUSY`, and vice versa.
  With it, the second open must match the running rate or gets `REP_ERR_BUSY`.
- Descriptor: microphone count and which channels carry them, supported rates.
- Pending: (1) number of populated microphones and ES7210 channel mapping on
  each board — method: record each channel with a tap near each port;
  criterion: documented mapping, other channels near silence. (2) duplex —
  method: play a tone while recording; criterion: no clock glitch on either
  stream, with the echo level measured.

### 6.8 `motion` (0x08)

- `subscribe(sensors, period_ms, flags, out_handle)` — the reply contains the
  granted period. Samples are `int32` triples in mg and mdps in the **display
  frame**: x to the right of the screen, y to its top, z out of the screen
  toward the viewer. One accelerometer plus gyroscope sample fills the 24 B
  payload.
- `read_latest(handle, out)`; with `F_BATCH`, `read_batch(handle, buf, cap)`
  from a system ring for rates the event queue should not carry.
- Derived features, each a bit: `F_ORIENTATION` (face up/down, tilt),
  `F_TAP`, `F_WAKE_ON_MOTION`, `F_STEPS`. Tap, wake-on-motion and steps depend
  on the QMI8658 variant and interrupt wiring and stay off until verified
  (roadmap E5).
- The sensor runs only while a subscription exists (E5). Rate and power
  measurements decide the allowed periods.

### 6.9 `power` (0x09)

- `battery(out)` — percent (with validity), flags `PRESENT`, `CHARGING`,
  `EXTERNAL_POWER`, `FULL`, `LOW`, `CRITICAL`; voltage (`F_VOLTAGE`); current
  (`F_CURRENT`); temperature (`F_TEMPERATURE`). On today's boards the 1.85B
  gauge offers all three and the 1.75C PMIC offers voltage only.
- `subscribe` — events on flag change or a percent step, with hysteresis.
- `vote_sleep_inhibit(max_ms, out_handle)` — `F_SLEEP_INHIBIT`; REP §25 item 25
  is open and stage 8 deliberately has no application inhibitors. Keep the
  feature bit off until that decision.

### 6.10 `time` (0x0A)

- `now(out)` — local days, local milliseconds since midnight, UTC offset,
  `monotonic_us` at which it held, and flags `VALID`, `PERSISTS_POWER_LOSS`
  (backed by an independent RTC; set on 1.85B, clear on 1.75C), `SYNCED`.
- Events: `MINUTE` (existing v3 clock event), `CHANGED` (jump or sync),
  `ZONE_CHANGED`.

### 6.11 `deadline` (0x0B)

Roadmap E4a/E4b/E3: deadlines keyed by package ID and a logical key, owned by
the system after the application unloads, able to wake the device from light
sleep and shown by a system notification. Arming, reading and cancelling are
the only application calls; firing never runs application code.

### 6.12 `storage` (0x0C)

- The v1 blob stays (512 B, RAM-backed, written after unload).
- Private files under `/storage/app-data/<id>` (roadmap EABI): `open`, `read`,
  `write`, `close`, `remove`, `list` as operations on `io_worker`, with a
  per-application quota. Paths are relative to the volume root; `..` and
  absolute paths are refused.
- Volumes: `PRIVATE` (always), `REMOVABLE` (`F_REMOVABLE`; microSD on 1.85B
  once a driver exists). Removal posts `SERVICE_STATE` and fails open handles
  with `REP_ERR_UNAVAILABLE`. No access to system partitions or other
  applications' data.

### 6.13 Settings, random, network, HTTP, media (0x0D–0x11)

Contracts as in roadmap E3, E1, E7a–c and E8, expressed with this document's
classes: settings are state with change events; random is a plain call;
network is a connectivity vote with state events; HTTP requests and media
playback are operations and sessions with cancellation acknowledged by a worker.

## 7. Implementation map (system side only, not ABI)

| Feature | 1.85B | 1.75C |
|---|---|---|
| Display | ST77916 LCD 360 × 360, PWM backlight | CO5300 AMOLED 466 × 466 (scaled), DCS brightness, `EMISSIVE` |
| Pointer | CST816S | CST9217 |
| Speaker | ES8311, PA GPIO9 | ES8311, PA GPIO46 |
| Microphones | ES7210, no driver | ES7210, no driver |
| Motion | QMI8658, INT via R51 to GPIO8 unverified, no driver | QMI8658, INT line disputed, no driver |
| Battery | BQ27220: percent, voltage, current, temperature | AXP2101: percent, voltage, charging |
| Time persistence | PCF85063 | none |
| Removable storage | microSD (SDMMC), no driver | none in the audit |
| Application buttons | none | none (PWR on GPIO3 Pending) |

## 8. What EABI delivers and what waits

EABI freezes §§3–5: common types, status codes, event layout, discovery,
service ID registry and lifecycle rules. It ships the services whose data or
drivers already exist: `core`, `ui`, `display` state, `audio_out`, `storage`
(blob and app-data), `power` battery state and `time`. Other services get
their header and getter in their own stage, following §6; until then
`service_info` reports them `ABSENT`. No placeholder tables or empty
subsystems are added (AGENTS.md).

## 9. Open decisions

1. Accept this catalog and the service IDs as the ABI 4 baseline.
2. Microphone policy: mandatory recording indicator and a global switch.
3. Application votes for keep-on, brightness and sleep inhibit (REP §25 item 25).
4. Where the microphone stage sits in the roadmap (proposed: after E4c,
   because it shares arbitration and clocks with playback).
5. Per-instance quotas and queue depth (REP §25 item 24), from measurements.
