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

## Returning from `rep-nodev`

`rep-nodev` has no OTA commands. RS1 `REQUEST`, then `SELECT`, then `REBOOT`
alone fails: the safe-mode latch survives, the selected image boots in safe
mode, fails its self test and rolls back, and the other slot is then INVALID.
It happened once (B); the normal image was written back with ROM Download to
the running app partition only (NVS, storage and otadata untouched).
`REQUEST`, **`CLEAR`**, `SELECT`, `REBOOT` works (verified twice, C to A and
D to A).

The board ends on `c46a268` `rep` in both slots; packages, watch face and
battery settings as before.
