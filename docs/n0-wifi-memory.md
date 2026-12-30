# N0: internal heap with Wi-Fi on the 1.85B (2026-12-30)

Spike `f506f52` (branch `claude/project-thread-qfvme1`, not merged), 600 mAh
unit settings, temporary phone hotspot (credentials not recorded). Threshold:
minimum free internal heap >= 65536 B in every boot. **Result of this first
run: FAIL.**

**Superseded: the rerun after the memory work PASSES** (same day, `eabi` with
step 2 and the netspike patch, temporary phone hotspot). Lowest free internal
heap `boot_min` 96 140 B on `rep` with a full REP4 run and 14 verified HTTPS
GETs, 115 872 B on `rep-nodev` idle with 7 GETs; no `alloc_failed`, panic or
watchdog. REP4 was 63/64: `memory stable across cycles` saw the radio being
switched on and off ([audit §9.4](internal-heap-audit.md)). Full table:
[memory-series.md](memory-series.md). The sections below record the first run
and its analysis.

| Run | Minimum internal free | REP4 alongside | alloc_failed, panic, WDT |
|---|---|---|---|
| partial: init and scan, no credentials | 23 664 B | aborted after 29 PASS, 1 FAIL (launch refused) | none |
| full: connect, verified HTTPS GET | 14 648 B | aborted after 4 PASS, 2 FAIL (launch refused) | 0, none, none |

The full run had 5 successful GETs (status 200, 577 B) in one boot; the
criterion of three during a complete REP4 run could not be met because the
suite aborted. Before Wi-Fi (`before_netif`) the spike image already had a
minimum of 55 168 B, below the threshold (the normal image: about 75 KB).
After deinit about 78.9 KB is free (80.2 KB before the first start, 88.4 KB
before the netif). Lowest free PSRAM 6 167 504 B; smallest client stack
headroom 3 652 B.

## Lines of the full run (one boot)

```text
before_netif free=88383 min=55168 largest=31744 psram=6399236
off free=80215 min=48184 largest=31744 psram=6398644
started free=29627 min=27840 largest=21504 psram=6333536
online free=29351 min=27824 largest=20480 psram=6331932
open: ESP_ERR_HTTP_CONNECT
linger free=29387 min=23324 largest=20480 psram=6331436
deinit free=79399 min=23324 largest=30720 psram=6397824
off free=79399 min=23324 largest=30720 psram=6397848
started free=29351 min=23324 largest=20480 psram=6332740
online free=29315 min=23324 largest=20480 psram=6331912
get status=200 bytes=577 read=0 stack_free=3700
connected_tls free=23563 min=22160 largest=15360 psram=6322672
linger free=29135 min=22160 largest=15360 psram=6331576
deinit free=79183 min=22160 largest=30720 psram=6397632
--- REP4 start ---
off free=78891 min=22160 largest=30720 psram=6242676
started free=28863 min=22160 largest=15360 psram=6177568
online free=28819 min=22160 largest=15360 psram=6176740
get status=200 bytes=577 read=0 stack_free=3696
connected_tls free=18783 min=14648 largest=8192 psram=6167504
linger free=28839 min=14648 largest=15360 psram=6200260
deinit free=78911 min=14648 largest=30720 psram=6266324
off free=78911 min=14648 largest=30720 psram=6266332
started free=28887 min=14648 largest=15360 psram=6201224
online free=28879 min=14648 largest=15360 psram=6200400
get status=200 bytes=577 read=0 stack_free=3652
connected_tls free=23247 min=14648 largest=12288 psram=6191172
linger free=28843 min=14648 largest=15360 psram=6200084
deinit free=78911 min=14648 largest=30720 psram=6266140
off free=78911 min=14648 largest=30720 psram=6266140
started free=28887 min=14648 largest=15360 psram=6201032
online free=28843 min=14648 largest=15360 psram=6200192
get status=200 bytes=577 read=0 stack_free=3696
connected_tls free=23255 min=14648 largest=12288 psram=6190984
linger free=28879 min=14648 largest=15360 psram=6199860
deinit free=78911 min=14648 largest=30720 psram=6265928
off free=78911 min=14648 largest=30720 psram=6265928
started free=28887 min=14648 largest=15360 psram=6200820
online free=28879 min=14648 largest=15360 psram=6200000
--- REP4 przerwany ---
open: ESP_ERR_HTTP_CONNECT
linger free=28879 min=14648 largest=15360 psram=6196820
deinit free=78911 min=14648 largest=30720 psram=6266140
off free=78911 min=14648 largest=30720 psram=6266352
started free=28887 min=14648 largest=15360 psram=6201244
not connected
deinit free=78911 min=14648 largest=30720 psram=6266352
off free=78911 min=14648 largest=30720 psram=6266352
started free=28887 min=14648 largest=15360 psram=6201244
online free=28843 min=14648 largest=15360 psram=6200412
get status=200 bytes=577 read=0 stack_free=3700
connected_tls free=23255 min=14648 largest=12288 psram=6191200
linger free=28843 min=14648 largest=15360 psram=6200288
deinit free=78911 min=14648 largest=30720 psram=6266352
off free=78911 min=14648 largest=30720 psram=6266372
started free=28887 min=14648 largest=15360 psram=6201264
not connected
deinit free=78911 min=14648 largest=30720 psram=6266372
off free=78911 min=14648 largest=30720 psram=6266584
started free=28907 min=14648 largest=15360 psram=6201476
not connected
deinit free=78911 min=14648 largest=30720 psram=6266584
off free=79035 min=14648 largest=30720 psram=6266880
started free=28895 min=14648 largest=15360 psram=6201476
not connected
deinit free=78911 min=14648 largest=30720 psram=6266584
off free=78911 min=14648 largest=30720 psram=6266584
started free=28907 min=14648 largest=15360 psram=6201476
online free=28879 min=14648 largest=15360 psram=6200652
```

## Analysis and variants (2026-12-30, cloud build, not measured)

**Where it went** (from the lines above):

| Step | Internal free | Cost |
|---|---|---|
| netif and event loop | 88383 -> 80215 | 8.2 KB, kept |
| Wi-Fi init and start | 80215 -> 29627 | 50.6 KB, returned by deinit except about 1.3 KB |
| TLS request | about 28.8 -> 18.8..23.3 KB | 5.6..10 KB while it runs |

The low before Wi-Fi (55168 B against about 75 KB of the normal image)
matches the spike image's 17.5 KB of extra static DIRAM (linker map: libphy
8.5, libpp 3.8, net80211 and esp_wifi 1.8, other 3.4) plus the spike's 4 KB
control task. It is the boot's own low, 33 KB under the free heap there, not
a runtime use.

**Variant 2** (`8345126` on `claude/project-thread-qfvme1`): static RX buffers 4,
RX management buffers 2, no AMPDU, fewer TX buffers, no SoftAP, enterprise
Wi-Fi or IPv6, and 47220 B of zero-initialised buffers in PSRAM. Verified on
the built image (`nm`, linker map): static DIRAM 252474 -> 205210 B
(-47264 B); the default `rep` image is byte-for-byte the same size and
static DIRAM as before. `ESP_PHY_IRAM_OPT=n` saved nothing.

Moved: about 28 KB of development diagnostic buffers (absent from
`rep-nodev`) and about 19 KB of system state (ABI 4 core table, launcher and
watch face status copies, package registry, UI command queue and objects).
Selection, checked in the source: used from tasks only; no DMA, ISR, atomics,
locks or semaphores inside. The `rep` profile runs XIP from PSRAM, where the
[IDF guide](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s3/api-reference/peripherals/spi_flash/spi_flash_concurrency.html)
keeps the cache enabled during Flash writes; a non-XIP profile must not move
them. Timing of the paths that now read PSRAM is not measured.

**Prediction, not a measurement:** low under TLS = 14648 + 47264 (static) +
3..11 KB (fewer buffers) = **about 65..73 KB**, against 65536. The full REP4
suite never ran to the end with Wi-Fi, so its true low is unknown.

| Variant | Expected low | Cost |
|---|---|---|
| Wi-Fi options only | 18..26 KB, fails | throughput |
| Variant 2 (built) | 65..73 KB, thin margin | PSRAM 47 KB; dispatch gate to rerun if adopted |
| Variant 2 + audio DMA and buffers allocated only while audio is used | about 23 KB more ([audit](internal-heap-audit.md) §5) | audio change; a sound and a request cannot overlap |
| Only deferring Wi-Fi while audio plays | no gain | audio memory is allocated at boot |

Already in place and not a lever: Wi-Fi, lwIP and mbedTLS heap in PSRAM,
dynamic TLS buffers, Wi-Fi and lwIP IRAM options off, the HTTPS task stack in
PSRAM. Not proposed: the LVGL pool in PSRAM (failed its test), lowering
`SPIRAM_MALLOC_ALWAYSINTERNAL` (system-wide, unmeasured). Small unchecked
reserves: worker stacks about 5 KB, `log_ring` 5.4 KB.

**Recommendation:** measure variant 2 with the full REP4 suite. Below about
70 KB, add the on-demand audio allocation before N1. The threshold stays.
