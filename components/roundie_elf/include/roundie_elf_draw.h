#pragma once
/* ABI 4 draw service (docs/device-services.md section 12.5): the GUI task,
 * which owns the screen, presents the frames applications submit. */
#include <stdbool.h>
#include <stdint.h>

/* Once at boot: the canvas's logical size. Without it the service is absent. */
void roundie_elf_draw4_configure(uint16_t width, uint16_t height);
/* Called after a submit, no lock held (any task but an ISR). */
void roundie_elf_draw4_set_gui_wake(void (*wake)(void));

/* A submitted frame for the GUI. `pixels` is the frame's first pixel (RGB565,
 * `stride` bytes per row); only the rectangle x, y, width, height changed. */
typedef struct {
    uint32_t instance;
    uint32_t sequence;
    const uint8_t *pixels;
    uint32_t stride;
    int16_t x;
    int16_t y;
    uint16_t width;
    uint16_t height;
} roundie_elf_draw_frame_t;

/* GUI task: the waiting submit, held (section 8.4 step 6) until
 * roundie_elf_draw4_done(); false without one or when the instance stops
 * (the submit is then dropped). */
bool roundie_elf_draw4_take(roundie_elf_draw_frame_t *out);
/* GUI task: the frame from take() is copied; posts FRAME_DONE. */
void roundie_elf_draw4_done(const roundie_elf_draw_frame_t *frame, uint32_t copy_us);
