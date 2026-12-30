#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* io_worker: the one owner of /storage after startup (docs/storage-io.md, P1).
 * It runs the package, face, launcher and import service loop and executes the
 * forwarded !RP1, !RF1 and !RE1 lines. */

/* Bounded wait for a park at a 4 KiB chunk boundary (requirement 3). */
#define ROUNDIE_IO_PARK_TIMEOUT_US 250000

/* Main task, before system_worker starts. Without CONFIG_ROUNDIE_APP_RUNTIME it
 * does nothing. */
esp_err_t roundie_io_worker_start(void);

/* Any task (not an ISR), no lock held: io_worker has work (E5b). It sleeps
 * until a wake, its watchdog heartbeat or, while an import runs, the next
 * import step. Before io_worker starts it does nothing. */
void roundie_io_worker_wake(void);

/* system_worker: hand a line over without waiting; a full queue answers BUSY. */
void roundie_io_worker_forward(const char *line, bool discard);

/* system_worker: ask io_worker to park between two VFS calls and wait at most
 * timeout_us for it. True once parked (or when there is no io_worker); false
 * on timeout, with the request withdrawn. A successful park lasts until
 * roundie_io_worker_resume. */
bool roundie_io_worker_park(int64_t timeout_us);
void roundie_io_worker_resume(void);
/* The same without waiting (a transition step): request a park, then ask
 * whether io_worker is parked for that request; an older acknowledgement does
 * not count. roundie_io_worker_resume withdraws it. */
uint32_t roundie_io_worker_park_request(void);
bool roundie_io_worker_parked(uint32_t epoch);

/* Development builds only (CONFIG_ROUNDIE_DEV_ELF): io_worker stops serving for
 * stall_ms, feeding its watchdog, so tests can check that system_worker paths
 * (Safe Mode) do not depend on it. */
void roundie_io_worker_stall(uint32_t stall_ms);

/* Development builds only (CONFIG_ROUNDIE_DEV_ELF), called by RS1: IOSTAT
 * [RESET], IOPARK and BURN <ms> <core 0|1|2=both> <priority 1..3> (P1 step 4
 * measurements). Writes its own reply and returns true when it handled the
 * operation; false otherwise and in other builds. */
bool roundie_io_worker_dev_command(const char *operation, const char *id);
