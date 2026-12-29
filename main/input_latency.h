#pragma once

#include <stdbool.h>
#include <stdint.h>

/* E5b.2 software input latency (docs/performance-tracing.md section 11),
 * development images only (CONFIG_ROUNDIE_DEV_ELF); no-ops otherwise. From a
 * touch or BOOT interrupt (the GUI wake) to the first GUI pass, the first
 * touch read and the first LCD transfer start after it. Not touch to photon:
 * the panel's own scan and the controller's report delay are not seen. */
void roundie_input_latency_isr(void);   /* interrupt context */
void roundie_input_latency_pass(void);  /* GUI task: a pass starts */
void roundie_input_latency_read(void);  /* GUI task: a touch read starts */
void roundie_input_latency_flush(void); /* GUI task: an LCD transfer starts */
/* RS1 INLAT and INLAT RESET; false for any other operation. */
bool roundie_input_latency_command(const char *operation, const char *id);
