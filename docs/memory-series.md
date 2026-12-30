# Internal memory series on the 1.85B (2026-12-30)

600 mAh unit settings, same night, no hotspot, no code change. Heap values in
bytes from RS1 HEALTH (`internal_free`, `internal_min`, `internal_largest`,
`psram_free`) and, for the spikes, from the `netspike:` lines. HEALTH of the
normal images reports no DMA-capable figures. 64 KiB = 65 536 B.

## RS1 HEALTH

| Image | When | free | minimum since boot | largest | psram_free | alloc_failed |
|---|---|---|---|---|---|---|
| A `rep` `c46a268` | 60 s | 108 955 | 75 596 | 36 864 | 7 109 052 | 0 |
| A | after REP4 | 108 691 | 75 340 | 34 816 | 6 984 124 | 0 |
| B `rep-nodev` `c46a268` | 60 s | 138 267 | 104 908 | 65 536 | 7 189 140 | 0 |
| Step 1 `rep` `c3f851b` | 60 s | 155 859 | 118 896 | 81 920 | 6 929 164 | 0 |
| Step 1 | after REP4 | 155 831 | 122 480 | 81 920 | 6 936 848 | 0 |

## REP4

| Image | Result | Refused launches |
|---|---|---|
| A | 64 PASS, 0 FAIL | none |
| C `rep` netspike `d297ff8`, scan only | 63 PASS, 1 FAIL: `memory stable across cycles` (Wi-Fi on in some cycles) | none |
| Step 1 | 64 PASS, 0 FAIL | none |

The panics and the one task watchdog in the A, C and step 1 logs are the
intentional fault steps; the three logs show the same set.

## Netspike, scan only (no `wifi.defaults`, so no connect and no TLS)

| Image | boot_min lowest | free lowest | phase_min lowest | largest lowest | dma_free lowest | dma_largest lowest | psram_free lowest |
|---|---|---|---|---|---|---|---|
| C `rep`, with REP4 | **56 976** | 89 239 | 89 007 | 31 744 | 81 499 | 31 744 | 6 402 812 |
| D `rep-nodev`, idle | 72 840 | 106 619 | 104 871 | 32 768 | 98 879 | 32 768 | 6 654 980 |

`before_netif` boot_min: C 102 496, D 114 784. Against the 64 KiB gate C is
**below** (scan alone, with REP4 alongside) and D is above (no REP4). The
spike logs no `stack_free` without an HTTPS request.

The earlier launch refusals did not occur (`executable-memory-reserve` not
seen), so the hypothesis about the loader's 49 152 B reserve was not tested:
free memory never fell near it.

## Step 1 smoke (`c3f851b`, branch `claude/project-thread-qz8juv`): PASS

REP4 64/64; coin, stopwatch, watch, minutnik and sound launched and stopped;
watch face changed between all three and restored; no unexpected panic or
watchdog; `alloc_failed` 0. Loading an ELF takes no internal memory: `before`
and `relocated` are equal in every sample (A: 581 samples, step 1: 581 plus
the five applications); lowest internal free with an application loaded
155 679 B (A: 108 491 B), largest block then 81 920 B. Against A: +46.9 KB
free, +43.3 KB minimum since boot, +44 KB largest block; PSRAM −180 KB.

## Where the memory goes between step 1 and the Wi-Fi scan (N1)

Step 1 image `4ebb423` plus the netspike patch
(`trace-archive/netspike/netspike-on-step1.patch`, not committed), `rep`,
600 mAh, no Wi-Fi data, one boot, scan cycles, no REP4.

| Point | free | window low (`phase_min`) | `boot_min` | change of `boot_min` |
|---|---|---|---|---|
| step 1 normal image, 60 s (series above) | 155 859 | – | 118 896 | |
| spike image, `before_netif` | 135 711 | – | 102 496 | −16 400 |
| `off` (netif, event loop) | 127 731 | 127 731 | 95 700 | −6 796 |
| `started` / `scanned` (first cycle) | 94 439 | 92 583 | 60 552 | −35 148 |
| series C, the same with REP4 | | 89 007 | 56 976 | −3 576 |

The four steps add up to the whole 61 920 B between 118 896 and 56 976.

`boot_min` is not a level the heap reached at one time.
`heap_caps_get_minimum_free_size` adds up each region's own lowest value. At
`before_netif` it is 33 215 B under `free` (boot-time allocations since
freed). When Wi-Fi starts, `boot_min` falls by exactly the drop of the
window (95 700 − 60 552 = 127 731 − 92 583 = 35 148), which happens only if
Wi-Fi takes its memory from regions that had no earlier dip: the boot dip and
the Wi-Fi allocation are in different regions and at different times. The
lowest simultaneous free memory with Wi-Fi running was 92 583 B (89 007 B
with REP4). The 64 KiB gate is defined on `boot_min` and is unchanged.

The region table printed after `before_netif` does not show the historic
lows: the spike's local-minimum window was already active and resets them to
the current free size (which is also why HEALTH `internal_min` of a spike
image is not its boot minimum). Which region holds the boot dip is therefore
not identified.

```text
phase=before_netif free=135711 phase_min=0 boot_min=102496 largest=63488 dma_free=127971 dma_phase_min=0 dma_largest=63488 psram_free=6594408
phase=off free=127731 phase_min=127731 boot_min=95700 largest=55296 dma_free=119991 dma_phase_min=119991 dma_largest=55296 psram_free=6593932
phase=started free=94439 phase_min=92583 boot_min=60552 largest=31744 dma_free=86719 dma_phase_min=84843 dma_largest=31744 psram_free=6558212
phase=scanned_no_credentials free=94359 phase_min=94111 boot_min=60552 largest=31744 dma_free=86619 dma_phase_min=86371 dma_largest=31744 psram_free=6557932
phase=deinit free=127055 phase_min=94319 boot_min=60552 largest=31744 dma_free=119315 dma_phase_min=86579 dma_largest=31744 psram_free=6593884
phase=idle_off free=127055 phase_min=127055 boot_min=60552 largest=31744 dma_free=119315 dma_phase_min=119315 dma_largest=31744 psram_free=6593884
```

```text
Heap summary for capabilities 0x00000800:
  At 0x3fcbf904 len 32767 free 32031 allocated 0 min_free 32031
    largest_free_block 31744 alloc_blocks 0 free_blocks 1 total_blocks 1
  At 0x600fe030 len 8120 free 7740 allocated 0 min_free 7740
    largest_free_block 7680 alloc_blocks 0 free_blocks 1 total_blocks 1
  At 0x3fce9710 len 22308 free 4 allocated 21108 min_free 4
    largest_free_block 0 alloc_blocks 115 free_blocks 0 total_blocks 115
  At 0x3fcf0000 len 32768 free 32032 allocated 0 min_free 32032
    largest_free_block 31744 alloc_blocks 0 free_blocks 1 total_blocks 1
  At 0x3fcba210 len 193792 free 63904 allocated 128540 min_free 63904
    largest_free_block 63488 alloc_blocks 102 free_blocks 1 total_blocks 103
  Totals:
    free 135711 allocated 149648 min_free 135711 largest_free_block 63488
```

## Returning from `rep-nodev`

`rep-nodev` has no OTA commands. RS1 `REQUEST`, then `SELECT`, then `REBOOT`
alone fails: the safe-mode latch survives, the selected image boots in safe
mode, fails its self test and rolls back, and the other slot is then INVALID.
It happened once (B); the normal image was written back with ROM Download to
the running app partition only (NVS, storage and otadata untouched).
`REQUEST`, **`CLEAR`**, `SELECT`, `REBOOT` works (verified twice, C to A and
D to A).

After N1 the board has `4ebb423` `rep` (0.3.266) in both slots; packages, watch face and
battery settings as before.

## Step 2 smoke (`f562404`, LVGL pool in PSRAM): PASS

1.85B, 600 mAh, 2026-12-30, not merged by this run. Baseline `4ebb423`.

| Point | Result |
|---|---|
| REP4 | 64/64 PASS |
| Apps and watch faces | five launched and stopped; face changed three times on a fresh boot and restored |
| HEALTH 60 s / after REP4 | free 204 891 / 204 599; minimum 171 532 / 171 248; largest 131 072; PSRAM 7 012 588 / 6 887 660; `alloc_failed` 0 (step 1: free 155 859, minimum 118 896, largest 81 920) |
| OTA to the other slot and activation | VALID, no panic, watchdog or rollback |
| Interrupted upload (data stopped after 51 200 B) | phase IDLE within 25 s; no flush while the update view was up, then one full redraw (18 flushes) when it was removed |
| Look of the update view and of the face after it | **PENDING** (needs eyes) |
| GUI benchmark outside OTA, 3 x `BENCH 300` per case | **PASS**: idle max 0.994, mean 0.988; during a package install max 1.065, mean 0.993 (limit 1.10) |

Not run: the benchmark during OTA (excluded by the accepted requirement).

Right after the REP4 fault steps the face store refuses selection
(`face-admission`) until a restart; seen with step 2 here and with the step 1
image before, so it is not a step 2 change.

### Netspike on step 2, scan only, with REP4: PASS for the 64 KiB gate

`trace-archive/netspike/netspike-on-step2.patch`, no `wifi.defaults`.

| boot_min lowest | free lowest | phase_min lowest | largest lowest | dma_free lowest | psram_free lowest |
|---|---|---|---|---|---|
| 102 660 | 137 991 | 134 691 | 61 440 | 130 251 | 6 352 260 |

`before_netif`: boot_min 151 248, free 184 463. REP4 63 PASS, 1 FAIL
(`memory stable across cycles`, the same artefact as series C: Wi-Fi is on in
some cycles). `alloc_failed` 0; only the intentional fault panics. No HTTPS:
connect and TLS are not measured.

The board ends on `4ebb423` `rep` (0.3.266) in both slots, face, packages and
battery settings as before.

## Step 3 smoke (`1d5cefd`, less code in IRAM): FAIL (GUI frame time)

1.85B, 600 mAh, 2026-12-30, not merged by this run. Baseline: `eabi` with
step 2 (the same code as `f562404`, so its benchmark figures are the
baseline). One run per point.

| Point | Result |
|---|---|
| REP4 | 64/64 PASS |
| motion, audio_out, audio_in (2 cycles) | 15 PASS, 0 FAIL; no I2C or codec errors; the only I2S errors are the known `channel has not been enabled` lines |
| OTA to the other slot and activation | VALID, no unexpected panic, watchdog or rollback |
| Face store after REP4 | `fallback_only` 1 until restart, as the code analysis predicted |
| HEALTH 60 s / after REP4 | free 222 555 / 222 271; minimum 189 220 / 188 956; largest 147 456; PSRAM 7 011 372 / 6 886 444; `alloc_failed` 0 (step 2: free 204 891, minimum 171 532, largest 131 072) |
| **GUI benchmark**, 3 x `BENCH 300` per case | **FAIL**: mean frame period idle **1.137**, during a package install **1.130** of step 2 (limit 1.10). Maximum: 1.060 and 1.002. All frames complete, 0 display errors |
| Netspike, scan only, with REP4 | PASS for the 64 KiB gate: boot_min 120 512, free 155 999, phase_min 152 543, largest 77 824, dma_free 148 259, psram_free 6 351 060; REP4 63/64 (the same artefact) |

Mean frame period: idle 70 382 -> 80 001 us, during a package install
71 299 -> 80 580 us. Before the network starts, `boot_min` is 33 215 and
32 859 B under `free`, matching the explanation of a reserve pool added after
start. The netspike build is kept (worktree `n3`) for the HTTPS measurement.

The board ends on `eabi` `rep` (0.3.271) in both slots.

## ELF input buffer freed after load (`882ebcd`): PASS

1.85B, 2026-12-30, image 0.3.272. Five applications launched and stopped
three times after boot, and twice after REP4 (64/64): PSRAM returns exactly to
the level after the first launch of that boot (6 881 512 B; 6 887 660 B after
REP4), internal free unchanged, `alloc_failed` 0, only the intentional fault
panics. Cherry-picked into `eabi`; the reverted step 3 does not come with it.

## HTTPS with a hotspot: PASS for the 64 KiB gate (N0 rerun)

1.85B, 600 mAh, 2026-12-30, current `eabi` (step 2 and `882ebcd`) with
`trace-archive/netspike/netspike-on-step2.patch`; temporary phone hotspot,
credentials not recorded. Minima are over all netspike lines.

| Image | free | phase_min | boot_min | largest | dma_free | dma_phase_min | dma_largest | psram_free | stack_free | HTTPS 200 |
|---|---|---|---|---|---|---|---|---|---|---|
| `rep`, with full REP4 | 132 603 | 128 171 | **96 140** | 59 392 | 124 863 | 120 431 | 59 392 | 6 249 400 | 3 632 | 14, all during REP4 |
| `rep-nodev`, idle | 149 275 | 147 903 | **115 872** | 73 728 | 141 535 | 140 163 | 73 728 | 6 488 808 | 3 644 | 7 |

`before_netif`: boot_min 151 152 (`rep`) and 163 440 (`rep-nodev`).
`alloc_failed` 0; no panic or watchdog beyond the intentional fault steps.
REP4 63 PASS, 1 FAIL (`memory stable across cycles`, the same artefact as
with the scan: Wi-Fi is on in some cycles), so not the 64/64 of a run without
the spike. Every GET returned 200 (577 B); no connect failure. The return from
`rep-nodev` with `REQUEST`, `CLEAR`, `SELECT`, `REBOOT` worked. The earlier N0
FAIL (14 648 B) was with the old configuration.

The board ends on `eabi` `rep` (0.3.273) in both slots; the Wi-Fi settings
file and the images built with it are deleted.

## Audio on demand (`9316af1`): PASS

1.85B, 600 mAh, 2026-12-30, `rep`, fresh build directory; baseline `eabi`.

- Idle internal free 204 891 -> 219 215 B (+14 324), largest block 131 072 ->
  143 360 B. After recording and playback sessions it returns to
  218 939..219 207 B. `alloc_failed` 0.
- First recording after boot (24 000 samples), recording with the system
  tone, playback through the diagnostic stream during recording, five
  start/stop rounds, and a tone and recording with 32 KiB of internal memory
  held: no codec error, no overrun, no panic. First chunk 389..430 ms
  (baseline 398 ms). Tone level 608/555 (baseline 602/541).
- REP4 services `audio_out` and `audio_in`, 2 cycles each: 10 PASS, 0 FAIL;
  `audio_out` includes the system tone preempting an application session,
  `audio_in` hears its own playback. Full REP4: 64/64.
- A tone is refused (`ESP_ERR_INVALID_STATE`) while the diagnostic stream
  plays; that stream is not an application session, and the change does not
  touch this path.
- `i2s_channel_disable: the channel has not been enabled yet` is logged when
  the codec opens a capture, as on the baseline.
- The 250 ms start of a system alert, measured afterwards (log `sound start`,
  request to the first samples written to I2S, one sample each): idle 53 ms,
  preempting an application session (`audio_out`) 86 ms, during a recording
  46 ms. It leaves out what the DMA already holds (6 x 960 B, at most 90 ms
  at 16 kHz stereo). PASS.

A first run was invalid: a malformed `MIC` command of the test script was
refused, and `MICRESULT` with no recording then divided by zero
(`main/audio_diagnostics.c`, `block_frames` = 0, present before this change;
fixed since: it now answers `ESP_ERR_INVALID_STATE`), which left the board in safe mode. The rerun used valid commands.

## N1 Wi-Fi service without a hotspot (`41eb614`)

1.85B, 600 mAh, 2026-12-30, `rep` from `claude/network-n1` (on `eabi`
`a9de6fe`), fresh build directory, the branch's serial hub.

| Point | Result |
|---|---|
| Start, `status` | PASS: `no-config`, radio 0, no new errors |
| Wi-Fi switch survives a restart | **not tested in this run** (`RS1 REBOOT` does nothing outside safe mode; reported PASS by mistake). Tested on `4a5184c`, below |
| Fictional network, `connect 30` | `failed`, radio 0, but **after about 2.5 s, not the expected 15 s** (a disconnect event ends the network's turn) |
| Memory after the failed connect | free 193 515 -> 192 935 B (-580); **largest block 118 784 -> 81 920 B, until the next restart**; a second attempt changed nothing |
| SSID and password in the logs | PASS: neither in plain text. `LIST` replies carry the SSID in base64 by design |
| Full REP4 with a stored network | PASS: 64/64 |

Internal heap, `HEALTH` (`rep`): after start free 201 499, largest 126 976;
with a stored network 193 515 (the interface, about 8 KB); after REP4 free
193 239, largest 118 784. Lowest `boot_min` 122 008 B, during the connect
(floor 65 536). `alloc_failed` 0; no panic or watchdog beyond the intentional
fault steps. `HEALTH` has no DMA figure, so DMA free is not recorded. The
fictional network was removed afterwards. The hotspot part is not run.

## N1 retest without a hotspot (`4a5184c`)

1.85B, 600 mAh, 2026-12-30, `rep`, on `eabi` `ce70c4f`; hub from the branch.

- Fictional network, `connect 30`: `failed` and radio off after 15.0 s. PASS.
- Internal heap, `HEALTH`: before 201 855 B free, largest 126 976; after the
  first attempt 193 315 (-8 540, the interface is now created on first use),
  largest **81 920**; a second attempt changed neither.
- Switch across real restarts (`RS1 REQUEST`, `CLEAR`, `REBOOT`): `off` stays
  `disabled`, `on` stays `no-config`. PASS. Quick Settings toggle PENDING.
- SSID and password: absent from the hub logs as text, base64 and hex.
- Heap trace (`HEAP_TRACING_STANDALONE`, depth 8, one `connect 5`): 31
  internal allocations, 8 589 B, not freed by the radio session.

| Bytes | Allocation | Caller |
|---|---|---|
| 3 684 | task stack and TCB | `tcpip_init` (lwIP thread) |
| 2 916 | task stack and TCB | `esp_event_loop_create_default` |
| 680 | event loop and its queue | `esp_event_loop_create_default` |
| 212 | mailbox | `tcpip_init` |
| about 350 | netif, driver glue, lwIP lock and key | `netif_setup` |
| about 600 | one-time mutexes, semaphores, thread keys | `esp_wifi_init_internal`, PHY lock, supplicant event loop |
| 116 | `select` semaphore of `system_worker` | console, not the radio |

The free block of 81 920 B matches the space above the highest of these
allocations (`0x3fcd5430`, a supplicant/driver semaphore of a few bytes):
inferred from the addresses, not tested by moving them. The interface cannot
be removed in ESP-IDF, and the small locks are created once. Full list with
addresses: `trace-archive/n1-retest/heaptrace-symbols.txt` (local).
