#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "roundie_storage_import.h"

/* Device side of the importer (docs/usb-storage-mode-plan.md, gate G3). The
 * state machine is stepped by the system worker, the only caller of
 * PackageManager. The GUI task talks to it through a small mailbox and reads
 * a published copy of the status, so it never waits for storage work. */

/* Worker, once per loop: handles the mailbox, steps the run, publishes status.
 * True while a run is active: the worker keeps stepping it (E5b). Requests
 * from the GUI wake the worker. */
bool roundie_storage_import_poll(int64_t now_us);

/* GUI task. */
/* Storage-mode start, before the drive starts: allocates the importer's
 * state (internal RAM, never freed; the mode ends in a restart). False if
 * it cannot; the importer then stays idle. */
bool roundie_storage_import_allocate(void);
void roundie_storage_import_request(void); /* run over Inbox once the firmware owns the volume */
void roundie_storage_import_cancel(void);  /* the host took the volume back */
void roundie_storage_import_decide(bool install);
void roundie_storage_import_snapshot(roundie_import_status_t *out);
