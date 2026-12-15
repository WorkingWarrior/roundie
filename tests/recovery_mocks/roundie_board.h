/* Host stand-in for the part of roundie_board.h that recovery_diagnostics.c
 * uses: the development IMUNACK command. No motion sensor on the host. */
#pragma once
#include <stdint.h>

#define ROUNDIE_BOARD_CAP_MOTION (1U << 5)
#define ROUNDIE_BOARD_CAPABILITIES 0U

void roundie_board_motion_inject_nack(uint32_t duration_ms);
