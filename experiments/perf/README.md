# Display performance experiments A to D

Experiment branch only; no default changes. Accepted by the owner on
2026-12-30. Variants are built by `build.sh`; each reports its own
configuration in every `RP1 BENCH` reply (`cfg`; `view` 0 GDMA, 1 hold,
2 double).

| Series | Variants | Question |
|---|---|---|
| A | base, a36, a60, a240, a240-36, a240-60 | CPU clock and LCD strip height |
| B | base, b16, b1000, b16-1000 | refresh period and tick quantisation |
| D | base, hold, double; coh-gdma, coh-hold, coh-double | GDMA presentation and mixed frames |
| C | base and the best of A, B, D | with Wi-Fi and audio (ordered later) |

## Per variant (1.85B)

1. Install the image; confirm `cfg` and no reset. Record the boot `RS1 HEALTH`
   (free and largest internal, DMA free and largest, PSRAM, boot_min).
2. Full frames, launcher: `tools/roundie_display.py --port P bench 300`, 3 times.
3. Full frames, application: passive benchmark and `rep4_draw` together, 3 times:
   `... bench 200 --passive` started just before launching `rep4_draw`; keep
   the reply and `draw.txt` (application FPS and frame interval percentiles).
4. `RS1 HEALTH` again; keep the serial log.

`dma_done / span_us` is completed LCD transfers, `pixels * 2 / span_us` bytes.
`period_p` and `handler_p` are p50, p95, p99. None of these is panel scanout,
which is not measured. No power meter: energy stays PENDING.

## Coherence (coh-* only; their timings are not results)

`BENCH 30 P`, then launch `rep4_coherence` (12 s), then `BENCH`:
`checked`, `mixed`, `foreign`, `stale`, `render_overlaps`.
One run per boot (the stale check resets when a view is deleted).

## Stated before measuring

- A run counts only with `errors` 0, no reset and the expected `cfg`.
- An effect counts when it exceeds the spread of the base's repeats.
- `boot_min >= 65536` is reported per variant; a variant below it (60 lines is
  expected to be at risk) stays a study of potential, not a candidate.
- Coherence expectation: `mixed` > 0 for coh-gdma, 0 for coh-hold and
  coh-double; `foreign` and `stale` 0 everywhere; `checked` > 50.
