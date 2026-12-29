#include "roundie_dispatch_hist.h"

uint32_t roundie_dispatch_bin(uint32_t value_us)
{
    uint32_t bin = value_us / ROUNDIE_DISPATCH_BIN_US;
    if (bin >= ROUNDIE_DISPATCH_BINS - 1U) {
        return ROUNDIE_DISPATCH_BINS - 1U;
    }
    return bin;
}

void roundie_dispatch_add(roundie_dispatch_summary_t *summary, uint32_t *bins, uint32_t value_us)
{
    uint32_t bin = roundie_dispatch_bin(value_us);
    if (bins[bin] != UINT32_MAX) {
        bins[bin]++;
    }
    if (summary->count != UINT32_MAX) {
        summary->count++;
    }
    summary->sum_us += value_us;
    if (value_us > summary->max_us) {
        summary->max_us = value_us;
    }
}
