# N0: internal heap with Wi-Fi on the 1.85B (2026-12-30)

Spike `f506f52` (branch `claude/project-thread-qfvme1`, not merged), 600 mAh
unit settings, temporary phone hotspot (credentials not recorded). Threshold:
minimum free internal heap >= 65536 B in every boot. **Result: FAIL.**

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
