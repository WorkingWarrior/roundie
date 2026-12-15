#pragma once

#include <stdint.h>

/* P0 diagnostic experiment only (CONFIG_ROUNDIE_P0_ALLOCA_STRESS). */
void roundie_p0_alloca_stress_start(void);
uint32_t roundie_p0_alloca_stress_iterations(void);
