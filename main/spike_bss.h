#pragma once

/* Measurement spike N0: function-local buffers the linker fragment cannot
 * name. In PSRAM only in the spike build (main/spike_psram.lf has the rest). */
#include "sdkconfig.h"
#if CONFIG_ROUNDIE_NET_SPIKE
#include "esp_attr.h"
#define ROUNDIE_SPIKE_BSS EXT_RAM_BSS_ATTR
#else
#define ROUNDIE_SPIKE_BSS
#endif
