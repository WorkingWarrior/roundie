#!/bin/bash
# Builds the experiment variants (README.md) as REP images of the 1.85B, each
# in its own build-exp/NAME with its own sdkconfig. Needs ESP-IDF v6.1
# (export.sh). The checkout's sdkconfig.unit.<board>.defaults applies as usual.
#   experiments/perf/build.sh [NAME...]     (default: every variant)
set -euo pipefail
cd "$(dirname "$0")/../.."
declare -A variants=(
    [base]=""
    [a36]="strip36"
    [a60]="strip60"
    [a240]="cpu240"
    [a240-36]="cpu240 strip36"
    [a240-60]="cpu240 strip60"
    [b16]="refr16"
    [b1000]="hz1000"
    [b16-1000]="refr16 hz1000"
    [hold]="hold"
    [double]="double"
    [coh-gdma]="coherence"
    [coh-hold]="hold coherence"
    [coh-double]="double coherence"
)
order="base a36 a60 a240 a240-36 a240-60 b16 b1000 b16-1000 hold double coh-gdma coh-hold coh-double"
for name in ${@:-$order}; do
    extra=""
    for part in ${variants[$name]}; do
        extra="${extra:+$extra;}experiments/perf/$part.defaults"
    done
    build=build-exp/$name
    mkdir -p "$build"
    echo "== $name: ${extra:-defaults only}"
    idf.py -B "$build" -DROUNDIE_BOARD=waveshare_s3_touch_lcd_1_85b -DROUNDIE_PROFILE=rep \
        -DROUNDIE_EXTRA_DEFAULTS="$extra" -DSDKCONFIG="$build/sdkconfig" build > "$build/build.log" 2>&1 ||
        { tail -40 "$build/build.log" >&2; exit 1; }
    grep -c 'warning:' "$build/build.log" || true
    grep -E '^CONFIG_(ESP_DEFAULT_CPU_FREQ_MHZ|FREERTOS_HZ|LV_DEF_REFR_PERIOD|ROUNDIE_LCD_STRIP_LINES|ROUNDIE_LCD_DOUBLE_BUFFER|ROUNDIE_EXP_[A-Z_]*|SPIRAM_XIP_FROM_PSRAM)=' \
        "$build/sdkconfig" > "$build/config.txt"
    cat "$build/config.txt"
done
