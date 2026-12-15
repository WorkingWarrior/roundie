#include "watchdog_gap.h"

#include <stdatomic.h>
#include "sdkconfig.h"
#include "esp_timer.h"

#if CONFIG_ROUNDIE_DEV_ELF
static _Atomic int64_t last_us[ROUNDIE_WATCHDOG_GAP_COUNT];
static _Atomic int64_t max_us[ROUNDIE_WATCHDOG_GAP_COUNT];
#endif

void roundie_watchdog_gap_subscribed(roundie_watchdog_gap_site_t site)
{
#if CONFIG_ROUNDIE_DEV_ELF
    atomic_store(&last_us[site], esp_timer_get_time());
#else
    (void)site;
#endif
}

void roundie_watchdog_gap_fed(roundie_watchdog_gap_site_t site)
{
#if CONFIG_ROUNDIE_DEV_ELF
    int64_t now = esp_timer_get_time();
    int64_t last = atomic_exchange(&last_us[site], now);
    /* Each site has one writer (its own task); the reader only loads. */
    if (last != 0 && now - last > atomic_load(&max_us[site])) {
        atomic_store(&max_us[site], now - last);
    }
#else
    (void)site;
#endif
}

int64_t roundie_watchdog_gap_max_us(roundie_watchdog_gap_site_t site)
{
#if CONFIG_ROUNDIE_DEV_ELF
    return atomic_load(&max_us[site]);
#else
    (void)site;
    return -1;
#endif
}

void roundie_watchdog_gap_clear(void)
{
#if CONFIG_ROUNDIE_DEV_ELF
    for (int i = 0; i < ROUNDIE_WATCHDOG_GAP_COUNT; i++) {
        atomic_store(&max_us[i], 0);
    }
#endif
}
