/* roundie_dispatch_add/bin (components/roundie_elf/dispatch_hist.c). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "roundie_dispatch_hist.h"

int main(void)
{
    assert(roundie_dispatch_bin(0) == 0);
    assert(roundie_dispatch_bin(7) == 0);
    assert(roundie_dispatch_bin(8) == 1);
    assert(roundie_dispatch_bin(4087) == 510);
    assert(roundie_dispatch_bin(4088) == 511);
    assert(roundie_dispatch_bin(UINT32_MAX) == 511);

    static uint32_t bins[ROUNDIE_DISPATCH_BINS];
    roundie_dispatch_summary_t summary;
    memset(&summary, 0, sizeof(summary));
    roundie_dispatch_add(&summary, bins, 100);
    roundie_dispatch_add(&summary, bins, 5000);
    roundie_dispatch_add(&summary, bins, UINT32_MAX);
    assert(summary.count == 3);
    assert(summary.max_us == UINT32_MAX);
    assert(summary.sum_us == 100ULL + 5000ULL + UINT32_MAX);
    assert(bins[12] == 1);
    assert(bins[511] == 2);

    /* Saturation instead of wrapping. */
    bins[3] = UINT32_MAX;
    summary.count = UINT32_MAX;
    roundie_dispatch_add(&summary, bins, 24);
    assert(bins[3] == UINT32_MAX);
    assert(summary.count == UINT32_MAX);
    puts("dispatch_hist ok");
    return 0;
}
