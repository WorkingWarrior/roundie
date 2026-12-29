#pragma once
/* ABI 4 input service (docs/device-services.md section 12.4): the GUI task,
 * which owns touch and hit testing, reports the pointer inside the
 * application's view. */
#include <stdbool.h>
#include <stdint.h>

/* Once at boot: the view's logical size. Without it the service is absent. */
void roundie_elf_input4_configure(uint16_t width, uint16_t height);
/* GUI task: a touch sample inside the view (pressed) or the lift. */
void roundie_elf_input4_pointer(bool pressed, int32_t x, int32_t y);
/* GUI task: the system took the gesture (system gesture or control). */
void roundie_elf_input4_cancel(void);
