#pragma once
/* Restarts (docs/safe-mode.md, "Planned and fault restart").
 *
 * Every esp_restart(), IDF's OTA rollback reboot included, first waits until no
 * SPI flash operation is running and keeps the flash locked until the reset.
 * A planned restart calls roundie_restart_planned(), which also stores pending
 * settings and parks the storage writer. A fault restart (display, watchdog)
 * calls esp_restart() directly: no flush, no waiting for other components. */

/* Once, first thing in app_main(): registers the flash wait, so that it runs
 * after every shutdown handler registered later. */
void roundie_restart_init(void);
/* Once, by the task that writes settings: how to store the pending ones. */
void roundie_restart_set_flush(void (*flush)(void));
/* Does not return. */
void roundie_restart_planned(void) __attribute__((noreturn));
