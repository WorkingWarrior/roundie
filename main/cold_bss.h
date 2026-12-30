#pragma once

/* A cold function-local buffer: in PSRAM where psram_cold.lf applies, under
 * the same conditions and selection rule. */
#include "sdkconfig.h"

#if CONFIG_SPIRAM_XIP_FROM_PSRAM
#include "esp_attr.h"
#define ROUNDIE_COLD_BSS EXT_RAM_BSS_ATTR /* empty without external .bss */
#else
#define ROUNDIE_COLD_BSS
#endif
