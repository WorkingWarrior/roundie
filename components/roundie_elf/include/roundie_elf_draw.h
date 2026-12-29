#pragma once
/* ABI 4 draw service (docs/device-services.md section 12.5): the GUI task,
 * which owns the screen, presents the frames applications submit. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Once at boot: the canvas's logical size. Without it the service is absent. */
void roundie_elf_draw4_configure(uint16_t width, uint16_t height);
/* Called after a submit, no lock held (any task but an ISR). */
void roundie_elf_draw4_set_gui_wake(void (*wake)(void));

/* A submitted frame for the GUI. `pixels` is the frame's first pixel (RGB565,
 * `stride` bytes per row); only the rectangle x, y, width, height changed.
 * `widget` 0: the frame is the whole application view; otherwise it is
 * presented in that ui CANVAS widget (roundie_ui_render_canvas()). */
typedef struct {
    uint32_t instance;
    uint32_t widget;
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

/* ---- Resources (resource_load) ---- */

/* A resource as the reader returns it: `data` (from `allocate`, `length` bytes) is
 * the palette (palette_count entries of RGB565 u16, alpha u8, zero u8), then
 * the rows of pixel indices; format REP_DRAW_RESOURCE_I4 or _I8. */
typedef struct roundie_elf_resource {
    uint8_t format;
    uint16_t palette_count;
    uint16_t width;
    uint16_t height;
    uint32_t length;
    uint8_t *data;
} roundie_elf_resource_t;

/* Reads resource `index` of the section at `offset`, `length` bytes into the
 * package file `path`, checks its digest and its pixels, and stores it in
 * memory from `allocate` (the draw service's PSRAM; it frees it).
 * REP_OK; REP_ERR_INVALID: no such index or a malformed resource;
 * REP_ERR_IO: unreadable or a digest mismatch; REP_ERR_NO_MEMORY. Runs on the
 * storage worker; never called with a lock held. */
typedef int32_t (*roundie_elf_resource_reader_t)(const char *path, uint32_t offset, uint32_t length,
                                                 uint32_t index, void *(*allocate)(size_t size),
                                                 void (*release)(void *data), roundie_elf_resource_t *out);
/* Once at boot. Without a reader resource_load is REP_ERR_UNSUPPORTED. */
void roundie_elf_draw4_set_resource_reader(roundie_elf_resource_reader_t reader);
/* Before an application starts: its package's resource section (path NULL
 * or length 0: none). Cleared when the instance ends. */
void roundie_elf_draw4_bind_resources(const char *path, uint32_t offset, uint32_t length);
/* The storage worker (io_worker on the board): runs at most one
 * resource_load; true if more wait. */
bool roundie_elf_draw4_poll(void);
