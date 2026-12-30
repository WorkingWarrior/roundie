#pragma once

#include <stdbool.h>
#include "lvgl.h"

/* The static view shown while a firmware update writes or activates an image
 * (owner requirement, 2026-12-30). Rendered once; nothing is redrawn until the
 * update ends, so frame-time gates apply outside updates. GUI task only. */
void roundie_update_screen(lv_display_t *display, bool active);
