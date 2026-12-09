#pragma once
/* ABI 4 audio_out service (audio4.c, docs/device-services.md section 12.6). */

/* Once at boot, after the system audio output started (roundie_audio_init
 * returned ESP_OK) and before any application; without it the service is
 * ABSENT. */
void roundie_elf_audio4_configure(void);
