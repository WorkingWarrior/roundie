# Build sizes (VERIFIED: cloud build 2026-12-30, ESP-IDF v6.1 `fff9895c`, `tools/ci/build_firmware.sh`, 0 warnings)

`idf.py size`, bytes. `eabi` = `52394dd`, N1 = `d2c4f73`. Not a CI-qualified environment; static figures only.

| Image | Static DIRAM | .text | .bss | .data | PSRAM .bss | App image |
|---|---|---|---|---|---|---|
| eabi 1.85B `rep` | 131,858 | 64,887 | 43,792 | 23,179 | 54,396 | 1,320,112 |
| eabi 1.85B `rep-nodev` | 120,334 | 64,675 | 32,528 | 23,131 | 36,612 | 1,239,904 |
| eabi 1.75C `rep` | 129,262 | 64,463 | 43,288 | 21,511 | 51,316 | 1,287,664 |
| N1 1.85B `rep` | 149,466 | 73,903 | 44,624 | 30,939 | 66,644 | 1,811,424 |

N1 costs **+17,608 B static internal RAM** (+9,016 .text, +7,760 .data, +832 .bss), +12,248 B PSRAM and
+491 KB of image, with the radio never started.

N1 `rep` sdkconfig as built: `MBEDTLS_INTERNAL_MEM_ALLOC=y`, `EXTERNAL_MEM_ALLOC` and `DYNAMIC_BUFFER`
unset, `ESP_COREDUMP_ENABLE_TO_NONE=y`.

Largest internal (DIRAM) archives of eabi `rep`: `spi_flash` 19,952; `main` 18,334; `roundie_elf` 11,840;
`esp_hw_support` 9,423; FreeRTOS 9,106.
