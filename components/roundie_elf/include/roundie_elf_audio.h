#pragma once
#include <stdbool.h>
/* ABI 4 audio_out service (audio4.c, docs/device-services.md section 12.6). */

/* Once at boot, after the system audio output started (roundie_audio_init
 * returned ESP_OK) and before any application; without it the service is
 * ABSENT. */
void roundie_elf_audio4_configure(void);

/* ABI 4 audio_in service (audio_in4.c, section 12.8). Once at boot, after
 * roundie_audio_init and before any application; the service is offered only
 * when the system reports a ready capture path (roundie_audio_status). */
void roundie_elf_audio_in4_configure(void);
/* The user's microphone switch, any task. Off: a running session ends
 * REVOKED, open() returns REP_ERR_DENIED, the capture path stays off. */
void roundie_elf_audio_in4_set_allowed(bool allowed);
