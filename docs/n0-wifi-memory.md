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
```
