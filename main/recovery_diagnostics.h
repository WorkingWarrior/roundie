#pragma once

#include "roundie_boot_guard.h"

bool roundie_recovery_active(void);
bool roundie_recovery_skip_gui(void);
/* RS1 REQUEST with an application running waits this long for io_worker to
 * finish the teardown, then restarts into Safe Mode without it. Callbacks are
 * bounded by the soft callback budget (default 100 ms); a normal teardown
 * finishes well inside this. */
#define ROUNDIE_SAFE_TEARDOWN_TIMEOUT_US 3000000LL

/* Existing system worker only, same bounded framer as RT1/RO1. True while a
 * deferred Safe Mode restart waits: the worker polls again soon (E5b). */
bool roundie_recovery_poll(int64_t now_us);
void roundie_recovery_command(char *line, bool discard);
/* Registers the failed-allocation counter reported by RS1 HEALTH; call once
 * early in app_main. */
void roundie_recovery_health_init(void);
/* Once at boot after roundie_boot_persistence_init(): after a panic or
 * watchdog reset, copy the retained native crash record to NVS (bounded,
 * yields to settings; docs/safe-mode.md "Latch cause"). */
void roundie_recovery_store_crash(uint32_t raw_reset, const uint8_t image[32]);
/* Already-VALID images can reboot from headless recovery without passing the
 * GUI test; PENDING_VERIFY and in-flight updates remain blocked. */
bool roundie_recovery_restart_allowed(void);
bool roundie_recovery_confirmation_allowed(int ota_state);
