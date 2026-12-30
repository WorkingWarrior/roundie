# Network audit: ARCH-01..08 (N1, `d2c4f73`)

Scope: `/home/user/roundie-n1` at `d2c4f73`, ESP-IDF v6.1 (`fff9895c`). Nothing was run on a board.
Labels: **VERIFIED** (source read at the cited line, or host run), **INFERENCE** (follows from verified facts), **HYPOTHESIS**, **PENDING** (needs a board).
Severity: P0 = brick, data loss or crash in normal use; P1 = wrong behaviour users or the next slices (N3/N4) will hit; P2 = rare, bounded or documentation.
`svc` = `components/roundie_network/idf/service.c`, `pol` = `components/roundie_network/policy.c`, `spec` = `docs/device-services.md`.

Reproductions: `repro/run.sh [N1 tree]`, output in `repro/output.txt`. `policy_events.c` and `policy_deadline.c` link the real `policy.c`. `service_harness.c` links the real `service.c`, `policy.c` and `credentials.c` against pthread stand-ins for FreeRTOS and a fake driver. The harness injects delays, failures and event timing: it proves what the service does *if* the driver behaves so, not how often that happens. Its times are simulated.

| Claim | Verdict | Sev. | Kind |
|---|---|---|---|
| ARCH-01 init policy | CONFIRMED (changed 3 times; the last version is unmeasured) | P2 | structural |
| ARCH-02 sleep during driver init | CONFIRMED for a worker start; REFUTED today for `prepare()` | P1 | structural (state model) |
| ARCH-03 failed deinit, stop timeout | CONFIRMED | P1 | implementation + sleep policy |
| ARCH-04 OTA and network | CONFIRMED (no guarantee in any phase) | P2 today, P1 with N4 | structural |
| ARCH-05 coalesced events | CONFIRMED | P1 | implementation; event model structural |
| ARCH-06 deadlines | CONFIRMED, worse than claimed (74.8 s, starvation) | P1 before N4 | structural |
| ARCH-07 spec contradictions | CONFIRMED | P1 before N4 | structural (spec) |
| ARCH-08 rollback | PARTLY (network yes; audio capture sound) | P2 | implementation |

No P0 found.

## ARCH-01 Wi-Fi init policy

What each commit did (VERIFIED, `git show`):

| Commit | Interface and event loop | Driver | Other |
|---|---|---|---|
| `544600a` | at boot if a network is stored, **even with the switch off**; else in `change()`, called with `lock` held | `esp_wifi_init/deinit` per session | - |
| `558bb00` | lazily, on the first radio start | per session | network list to PSRAM |
| `4a5184c` | unchanged (lazy) | per session, `nvs_enable = 0` | retry until 15 s; leak trace. **Not an init policy change** |
| `d2c4f73` | at boot if switch on **and** a network stored, or when the first is added (`svc:350-352, 532-540`) | additionally one init + deinit without start (`prepare()`, `svc:139-156`) | sessions unchanged |

Evidence behind the changes: largest internal block 118 784 -> 81 920 B on `41eb614`, 126 976 -> 81 920 B on `4a5184c` (`docs/memory-series.md`, N1 sections). The gain of `d2c4f73` is **PENDING**: its commit message says "not run on a board".

Doubt about the mechanism of `d2c4f73` (INFERENCE): the comment `svc:132-138` says the permanent locks no longer land among the driver's buffers. But in `esp_wifi_init` only the power-domain lock precedes the buffers (`wifi_init.c:462`); `esp_wifi_init_internal` (471), `esp_phy_modem_init` (478) and `esp_supplicant_init` (512) follow or contain them. So `prepare()` still places those locks among live driver buffers, only earlier in boot. The retest names exactly such a lock as the block's limit. It may still help because later boot allocations fill the hole. Allocations first made by `esp_wifi_start`, association or DHCP are not covered at all.

Target policy:
- **Permanent, once per boot:** lwIP thread, default event loop, STA netif, two handlers, driver one-time locks. ESP-IDF cannot remove lwIP (`esp_netif_deinit` returns `NOT_SUPPORTED`).
- **When:** one deterministic point in boot, keyed only on "network feature usable in this boot" (normal mode, switch on, network stored). First use later in the boot is an accepted, documented one-time loss.
- **Per session:** driver, its buffers, PHY, worker stack.
- One owner, one state (`UNPREPARED -> PREPARED -> ...`), not `netif_ready` + `done` + `worker_running` used as a mutex.
- Accept only with a board trace: largest block before, after `prepare()`, after sessions 1 and 2. If no gain, drop the init/deinit and keep the netif part.

## ARCH-02 Light sleep during driver init

**Worker start: CONFIRMED (VERIFIED, code and host).** `policy.radio` becomes true in the step, but `radio_on` only after `netif_setup()` and `driver_init()` (`svc:201-211`). `roundie_network_suspend()` tests only `radio_on` (`svc:444-457`), so it returns true at once. `power_manager.c:422-426` then calls `light_sleep()` without even its warning. Host: `suspend() = true after 0 ms`, driver `initialising=1`; 299 ms later, still before `resume()`, RF was **started**.

- `block()` does not abort a start in progress: `radio_start()` never rechecks blockers, so it goes on to `esp_wifi_start()` and `esp_wifi_connect()`; only the next policy step stops it.
- `light_sleep()` first waits up to about 1 s for an RTC second (`reference_edge`, `power_manager.c:260`). That usually lets the worker finish, but also means sleep can hit init, RF on, or stop. Without a valid RTC there is no such delay (INFERENCE).
- ESP-IDF requires `esp_wifi_stop` before light sleep (`sleep_modes.rst:50`). The effect on this board is PENDING.
- Reachability today: only `RN1 CONNECT` and the switch create demand, so it is mostly a development path. With N3 (SNTP) and N4 it becomes ordinary.

**`prepare()`: REFUTED for today's callers (VERIFIED).** At boot it runs at `main.c:2002`, before `roundie_power_gui_bind` (`main.c:2176`); until then the power worker returns on `board == NULL` (`power_manager.c:345`). At runtime `change()` is called only from the RN1 console, on `system_worker` (`main.c:835`), the same task that enters sleep. It is a latent hole: the header allows any single task (`roundie_network.h`), and `suspend()` would not see it, because `prepare()` sets no visible state.

P1, structural: one boolean stands for a multi-step lifecycle. Direction: publish an explicit state (OFF, STARTING, ON, STOPPING, FAULT) before the first driver call, `prepare()` included; suspend waits for OFF; the start path rechecks blockers between steps.

## ARCH-03 Failed deinit and stop timeout

**CONFIRMED (VERIFIED, code and host).** `radio_stop()` ignores the results of disconnect and stop, logs a deinit error and still clears `radio_on` (`svc:225-238`). ESP-IDF refuses deinit when not stopped (`wifi_init.c:208-211`) and then stays initialised.
- `suspend()` reports "radio off" with the driver alive.
- The next start gets `ESP_ERR_INVALID_STATE` (`wifi_init.c:374-377`), then `FAILED`. `radio_stop()` now skips deinit since `radio_on` is false, so it never recovers until a restart. Host: one failed deinit, every later request `FAILED`.
- `prepare()` has the same hole: a failed deinit leaves the driver initialised with `radio_on=false` (host `prepare_fails`).
- Likelihood is low: it needs `esp_wifi_stop` or deinit to fail. No occurrence is recorded.

**Timeout policy (VERIFIED):** after 2 s `power_manager.c:422-426` logs "Sleeping with the radio still stopping" and sleeps. This is deliberate (`roundie_network.h`: "the caller sleeps anyway"), and the spec says a request never blocks an explicit sleep, but the spec also says the radio stops *first* (`spec` §12.14.8). The storage wait just above aborts the sleep on timeout. Sleeping mid-stop breaks the ESP-IDF rule.

P1. Direction: keep the true driver state (FAULT is not OFF), retry deinit in the next stop and before the next start. On timeout, abort this sleep with a visible reason and retry, as storage does; after N failures choose a planned restart rather than sleep with RF on. That last choice is a product decision for the user.

## ARCH-04 OTA versus network

**CONFIRMED: the network is not guaranteed stopped before, or during, OTA (VERIFIED by reading; not run).** Order for `RO1 BEGIN`, on `system_worker`: storage claim -> `roundie_ota_execute` (`ota_diagnostics.c:212`) -> `esp_ota_begin` (`ota.c:224`) -> phase RECEIVING (`ota.c:233`) -> `publish()` (`ota_diagnostics.c:219`) -> GUI wake -> the next GUI pass calls `roundie_network_block(UPDATE)` (`main.c:2330-2335`) -> the network worker stops the radio. Nobody waits for the last step.

| Phase | Network blocked? |
|---|---|
| before `esp_ota_begin` | no; BEGIN neither asks nor waits |
| RECEIVING | after the next GUI pass, asynchronously |
| VERIFYING | set and left inside one call (`roundie_ota_finish`), so the GUI does not see it; the block from RECEIVING holds |
| READY (up to 300 s, `ota.c:13`) | **no**: not in `updating`; the radio may start again |
| ACTIVATE | `esp_ota_set_boot_partition` (`ota.c:347`) runs before the block returns |
| error, abort, timeout | phase IDLE, unblocked on the next GUI pass; level-based, so no stuck block found |

- `prepare()` ignores blockers: `RN1 ADD` during an update initialises the driver (host `prepare_blocked`).
- The result depends on the GUI loop running, though the producer (`system_worker`) could call `block` directly.
- Severity: ESP-IDF supports Flash writes with Wi-Fi on (it is how OTA over Wi-Fi works), so I found no corruption path. This is a broken contract (`spec` §12.14.8 "stops the radio first") plus memory and timing risk: P2 today, P1 once requests are common.

Direction: `system_worker` takes a synchronous network lease (block, then wait for OFF, bounded) before `esp_ota_begin` and refuses BEGIN with a transient reason otherwise, like the existing storage claim. Release it on IDLE; decide READY explicitly.

## ARCH-05 Coalesced events

**CONFIRMED (VERIFIED on the host, `tests/test_network.c` passes on the same tree).**

| Sequence after DO_START | Result |
|---|---|
| GOT_IP, then DISCONNECTED, two steps | ONLINE, then DO_CONNECT: correct |
| both bits in one step while connecting | **DO_NOTHING, ONLINE, wait UINT32_MAX** |
| both bits while already ONLINE | DO_CONNECT: correct |
| DISCONNECTED, then GOT_IP, two steps | next network, then ONLINE on it: correct only if the IP is that network's |
| late GOT_IP of network 0 during network 1's turn | **false ONLINE** on index 1 |
| late DISCONNECTED of network 0 during network 1's turn | network 1's turn is lost; with two networks the attempt ends FAILED |
| both bits with a list change | DO_STOP; events ignored while off: correct |
| late GOT_IP or both, after a new session started | **false ONLINE** |

Cause: `pol:64` tests GOT_IP and returns before DISCONNECTED (`pol:68`); the bit set (`svc:78, 85`) keeps neither order nor attempt number. Inside one attempt the only physical order is GOT_IP then DISCONNECTED, since the driver does not reconnect by itself (INFERENCE), so "disconnected wins" is right there.

Consequence at service level (host `both_events`): ONLINE with no link after 60 s; a second user does not help, and release plus a new request within the 10 s linger keeps it. It ends only when unused for 10 s, blocked, switched off or the list changes. Trigger: the link drops before the priority-2 worker runs after GOT_IP. The frequency is PENDING.

The table is policy level. In the service, `connect_to()` clears the bits and filters its own disconnect by reason 8 (`svc:81-84, 171-176`), which covers late DISCONNECTED in the normal case. A GOT_IP already queued in the system event task is not filtered (host `late_ip`); the window is narrow because that task has priority 20 (INFERENCE).

Test gap (VERIFIED): no case passes more than one bit or an event of an earlier attempt.

P1. Direction: tag events with an attempt number set at connect; drop old ones; within an attempt keep the last link state rather than a set. Cross-check ONLINE against the driver when a new user arrives. Add the table above as tests.

## ARCH-06 Deadlines and cancellation

**CONFIRMED, and understated (VERIFIED on the host).**
- 4 silent networks (associated, no DHCP): 60 000 ms. The 15 s end is checked only when a round ends (`pol:70-75`), so rounds of 14.8 s and 60 s give **74 800 ms**; the bound approaches 75 s. `spec` §12.14.5 says "until the attempt has lasted 15 s". 4 absent networks at 2.5 s each: 20 s.
- HTTP: 15 s default, 30 s maximum, "whole operation including connect" (`spec:2291`).
- **Starvation:** with network 0 silent and network 1 good, a caller with a 15 s deadline releases before turn 2; release stops the radio; the next request starts at index 0. Host: 10 requests, network 1 never tried.
- A user that joins at 14 s of a failing attempt is failed at 15 s with it: `fail()` records the newest request (`pol:22-27`).
- API gap: `acquire()` has no deadline, result or callback; a client can only poll `status()`. `release()` does cancel a connect at once when it is the last user.

Direction (contract):
1. The outermost operation creates one absolute monotonic deadline; every layer (queue wait, radio start, association, DHCP, SNTP, DNS, TCP, TLS, body) gets the same deadline and never adds its own total.
2. `acquire(deadline, token)` returns a lease with exactly one outcome: online, failed(reason), cancelled, expired. The attempt is bounded by the latest deadline among live leases; each lease expires on its own.
3. The per-network turn is a share of the remaining time, with a floor; start with the last good network and resume the rotation instead of restarting at 0.
4. Cancellation flows down (app STOP, switch off, sleep, OTA -> HTTP -> lease). Completion flows up only after the lower layer stopped touching buffers.
5. Blockers cancel with a distinct reason, not as a timeout.

## ARCH-07 Spec: detached operations, instance end, radio, memory test

**CONFIRMED (VERIFIED by reading; N4 does not exist yet, so this is a spec defect).**

| Statement A | Statement B | Conflict |
|---|---|---|
| §8.4 step 6: operations do not delay unload | §12.14.9: the instance counts as unloaded only after the radio is released | direct |
| §8.4: `T_ack` 200 ms, on expiry UNLOAD_BLOCKED (`manager.c:1226-1240`) | §12.14.9: "bounded wait", no value or outcome | if built as a hold, a slow deinit quarantines the application; deinit time is PENDING |
| §12.14.5: radio off 10 s after the last user | §12.14.9: `http` releases at once at instance end | N1 has no such call; `release()` while online always lingers (`pol:91-94`) |
| §8.3: work accepted before STOP still runs; sleep and OTA wait for storage jobs | §12.14.8: a detached POST is aborted by sleep, OTA, restart | DETACHED means two things; the spec should say so per service |
| §12.14.9: the test holds "by construction" | §12.14.9: a memory test must not leave a detached POST; N3 adds system users (SNTP) | the condition is not met by construction: any system user can hold about 50 KB (N0 measurement) between two samples |

The test compares internal and PSRAM free memory at ten launches, limit 2 048 B (`run_rep4_diag.py`, `diag()`). It measures global memory, while the requirement is per instance.

Direction: keep §8.4 as it is, so instance end never waits for the radio. Radio lifetime belongs to the network service and its leases, not to instances. Make the test wait for a *system quiescent* condition (radio OFF, no detached operations, bounded) before each sample, and fail with a separate reason if it is not reached. State per service whether DETACHED is "will run" or "best effort".

## ARCH-08 Rollback and re-init

**PARTLY.**

Network:
- `netif_setup()` (`svc:97-123`) has one flag for five steps and no rollback. If a handler registration fails after the interface exists, the retry calls `esp_netif_create_default_wifi_sta()` again; the duplicate key gives NULL (`esp_netif_lwip.c:803-808`) and ESP-IDF **asserts** (`wifi_default.c:436-437`). VERIFIED in source; host `netif_retry` reaches the second call. A recoverable error becomes a panic. It needs a failed small allocation: rare, P2.
- The `== NULL` check at `svc:109` is dead code: that function asserts on out-of-memory and never returns NULL.
- `prepare()`: a failed deinit is permanent, see ARCH-03.
- `radio_start()`: errors after driver init are undone properly by DO_STOP. An init failure is cleaned up by ESP-IDF itself, unless its own deinit fails.
- Worker creation failure (`svc:303-306`) is only logged: the state stays IDLE with a user waiting, until another call kicks it.

Others (VERIFIED by reading):
- `roundie_audio_capture_open()` rolls back fully and closes a half-open codec: a good model.
- `roundie_audio_init()` leaks the mutex, queue and codec if a later step fails; it runs once per boot and is never retried, so harmless.
- `roundie_board_speaker_start()` (1.85B `board.c:804-842`): after a codec failure it deletes the I2S channels but leaves `codec_control` set, so a retry answers "already started", and `microphone_channel` dangling. Not reachable today: the microphone starts only after a successful speaker start. P2.

Direction: per-step ownership (store the netif handle; each step idempotent), undo in reverse order, permanent failure as a reported state, no retry of steps that already succeeded.

## Other network defects found

| # | Defect | Evidence | Label | Sev. |
|---|---|---|---|---|
| N-1 | Entering Safe Mode at **runtime** does not stop the network: `roundie_boot_enter_safe` (`main.c:1027, 2286`) has no path to `block`. The spec only promises Safe Mode never *starts* it, but a running radio may even reconnect. | `svc`, `main.c` callers | VERIFIED (read) | P2 |
| N-2 | An AP that refuses the first join with reason 8 is taken for our own disconnect: `leaving` stays set when `esp_wifi_disconnect()` raised no event, so the turn waits the full 15 s. ESP-IDF documents reason 8 as also coming from the AP. | `svc:81-84, 171`; host `ap_leave`; `station-scenarios.rst:565` | VERIFIED if no event is raised; that part is PENDING | P2 |
| N-3 | `IP_EVENT_STA_LOST_IP` is not handled: an address lost without a disconnect leaves ONLINE. | `svc:116` registers GOT_IP only | VERIFIED (read) | P2 |
| N-4 | Any list edit, even a repeated ADD of the same network, drops a live connection. | `svc:530-531`, `pol:54-56` | VERIFIED (read) | P2 |
| N-5 | One driver error on one network (`set_config` or `connect`) fails the whole attempt; the others are not tried. | `svc:173-177`, `pol:57-59` | VERIFIED (read) | P2 |
| N-6 | `FAILED` with users still holding the network is never retried and nobody is told; a long-lived user must poll and re-acquire. | `pol:38-42` | VERIFIED (read); documented behaviour, but a trap for N3/N4 | P2 |

## Suggested order

1. Before N3/N4: one explicit radio state plus attempt numbers (closes ARCH-02, 03, 05 and N-2 together).
2. Spec decision on ARCH-06 and ARCH-07, before `http` is written.
3. Synchronous network lease for OTA and sleep (ARCH-04).
4. Board: heap trace for `d2c4f73` (ARCH-01), deinit duration, sleep during a radio start.
