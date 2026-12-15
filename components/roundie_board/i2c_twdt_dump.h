#pragma once

#include "driver/i2c_master.h"

/* P0 diagnostics (docs/progress.md, stage E5b.2): when the task watchdog
 * fires, print the shared I2C master bus's driver state and registers so a
 * hang inside the driver leaves evidence in the panic log. Read-only; the
 * watchdog's behavior is unchanged. */
void roundie_i2c_twdt_dump_register(i2c_master_bus_handle_t bus, int sda_gpio, int scl_gpio);
