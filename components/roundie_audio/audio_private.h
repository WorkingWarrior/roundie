#pragma once
/* Shared between audio.c (speaker) and capture.c (microphones); not public. */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "roundie_audio.h"

/* The I2S clock domain (docs/device-services.md 12.7): both directions run at
 * one sample rate. A direction claims the rate it opens the codec with; the
 * claim fails while the other direction holds another rate. */
bool roundie_audio_rate_claim(bool input, uint32_t rate);
void roundie_audio_rate_release(bool input);
/* A system sound claims the output at the input's rate, or at `preferred`
 * when nothing records; returns the rate claimed. */
uint32_t roundie_audio_rate_claim_sound(uint32_t preferred);
bool roundie_audio_valid_rate(uint32_t rate);

/* capture.c, from roundie_audio_init() once the speaker started. */
void roundie_audio_capture_start(roundie_board_t *board);
bool roundie_audio_capture_release_owner(uint32_t owner, uint32_t timeout_ms);
void roundie_audio_capture_status(roundie_audio_status_t *out);
