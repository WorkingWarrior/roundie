#pragma once

/* LVGL's built-in pool in PSRAM (docs/internal-heap-audit.md section 9, step 2),
 * included by LVGL through LV_MEM_POOL_INCLUDE. Only the GUI task uses the
 * pool: no ISR, DMA or Flash-disabled path (XIP keeps the cache enabled). */
#include "esp_heap_caps.h"

#define LV_MEM_POOL_ALLOC(size) heap_caps_malloc((size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
