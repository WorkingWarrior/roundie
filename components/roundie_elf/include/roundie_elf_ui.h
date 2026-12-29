#pragma once
/* ABI 4 ui service (docs/device-services.md section 12.2): widgets of the
 * application's view, realised by the GUI task through roundie_app_ui. */
#include <stdint.h>

/* Once at boot, after the GUI bridge is bound: the view's logical size
 * (360 x 360, the bridge's contract space). Without it the service is absent. */
void roundie_elf_ui4_configure(uint16_t width, uint16_t height);
