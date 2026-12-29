/* Diagnostic builds only (docs/performance-tracing.md). */
#include "esp_trace.h"
#include "roundie_trace.h"
#include "SEGGER_SYSVIEW.h"

/* ESP-IDF v6.1's esp_trace opens the encoder named by
 * CONFIG_ESP_TRACE_LIB_NAME, which is "ext" for an external library, while
 * espressif/esp_sysview 1.1.2 registers itself as "sysview": with the
 * defaults the boot aborts ("Encoder 'ext' not found", 0.3.139-trace on the
 * 1.85B). This overrides esp_trace's weak parameter hook with that name. */
esp_trace_open_params_t esp_trace_get_user_params(void)
{
    esp_trace_open_params_t params = {
        .core_cfg = NULL,
        .encoder_name = "sysview",
        .encoder_cfg = NULL,
        .transport_name = CONFIG_ESP_TRACE_TRANSPORT_NAME,
        .transport_cfg = NULL,
    };
    return params;
}

void roundie_trace_begin(uint32_t mark)
{
    SEGGER_SYSVIEW_OnUserStart(mark);
}

void roundie_trace_end(uint32_t mark)
{
    SEGGER_SYSVIEW_OnUserStop(mark);
}

int roundie_trace_recording(void)
{
    return SEGGER_SYSVIEW_IsStarted();
}
