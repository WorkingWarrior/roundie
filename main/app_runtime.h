#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Application runtime admission, independent of the development transports.
 * All entry points belong to the existing system worker. */
bool roundie_app_runtime_allowed(void); /* Confirmed normal/STABLE policy. */
bool roundie_app_runtime_busy(void); /* Native, package or staged work remains. */
/* Busy in a way a restart must respect. An application whose unload timed out
 * and was quarantined does not: the restart is the only way out of it (F4). */
bool roundie_app_runtime_blocks_restart(void);
/* Why roundie_app_runtime_busy() is true: "app" (an ELF is loaded or reserved),
 * "transfer" (an RE1/RP1 upload is open), "package" (a package job); NULL when idle. */
const char *roundie_app_runtime_busy_reason(void);
bool roundie_app_runtime_packages_ready(void); /* A package transaction would be admitted now. */
bool roundie_app_runtime_upload_busy(void);
bool roundie_app_runtime_admit(void);
void roundie_app_runtime_poll(int64_t now_us);
/* Once, before the first poll: the watch face store. fallback_only keeps
 * every installed face unused for this boot (the system face is shown). */
void roundie_app_runtime_faces_init(bool fallback_only);
