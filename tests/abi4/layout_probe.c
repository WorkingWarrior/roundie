/* Layout probe for the public ABI 4 headers (include/rep/rep4.h and
 * rep4_storage.h, rep4_power.h, rep4_display.h). Compiled,
 * never run: the numbers land in a dedicated section that
 * check_abi4_layout.py extracts with objcopy, so cross toolchains need no
 * target to execute. The manifest macro is expanded too, so its layout is
 * checked by the same compilers. */
#include "rep/rep4.h"
#include "rep/rep4_storage.h"
#include "rep/rep4_power.h"
#include "rep/rep4_display.h"

#define FIELD(type, member) (uint32_t)offsetof(type, member)

REP4_MANIFEST(rep4_probe_manifest, REP_PERMISSION_MIC,
              REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0),
              REP4_USE(REP_SVC_AUDIO_OUT, 1, 2));

__attribute__((used, section(".rep_layout"))) const uint32_t rep4_layout[] = {
    0x344C5952U, /* magic "RYL4" */
    (uint32_t)sizeof(void *),
    (uint32_t)_Alignof(uint64_t),
    (uint32_t)sizeof(rep_service_info_t),
    FIELD(rep_service_info_t, state),
    FIELD(rep_service_info_t, major_min),
    FIELD(rep_service_info_t, permission),
    FIELD(rep_service_info_t, features),
    (uint32_t)_Alignof(rep_service_info_t),
    (uint32_t)sizeof(rep_event_v4_t),
    FIELD(rep_event_v4_t, kind),
    FIELD(rep_event_v4_t, handle),
    FIELD(rep_event_v4_t, correlation),
    FIELD(rep_event_v4_t, monotonic_us),
    FIELD(rep_event_v4_t, status),
    FIELD(rep_event_v4_t, data),
    (uint32_t)_Alignof(rep_event_v4_t),
    (uint32_t)sizeof(rep_limits_t),
    FIELD(rep_limits_t, alloc_alignment),
    (uint32_t)sizeof(rep_system_info_t),
    FIELD(rep_system_info_t, firmware_version),
    FIELD(rep_system_info_t, locale),
    (uint32_t)sizeof(rep_context_v4_t),
    (uint32_t)sizeof(rep_table_header_t),
    (uint32_t)sizeof(rep_core_v1_t),
    FIELD(rep_core_v1_t, service_info),
    FIELD(rep_core_v1_t, handle_status),
    (uint32_t)sizeof(rep_descriptor_v4_t),
    FIELD(rep_descriptor_v4_t, on_event),
    FIELD(rep_descriptor_v4_t, destroy),
    (uint32_t)sizeof(rep_handle_status_t),
    FIELD(rep_handle_status_t, final_status),
    (uint32_t)sizeof(rep4_service_decl_t),
    FIELD(rep4_service_decl_t, features),
    (uint32_t)sizeof(rep4_manifest_header_t),
    FIELD(rep4_manifest_header_t, count),
    (uint32_t)sizeof(rep4_probe_manifest),
    FIELD(__typeof__(rep4_probe_manifest), services),
    (uint32_t)sizeof(rep_core_timer_event_t),
    (uint32_t)sizeof(rep_storage_completion_t),
    FIELD(rep_storage_completion_t, file_size),
    (uint32_t)sizeof(rep_storage_service_v1_t),
    FIELD(rep_storage_service_v1_t, write),
    FIELD(rep_storage_service_v1_t, result),
    (uint32_t)sizeof(rep_power_battery_t),
    FIELD(rep_power_battery_t, percent),
    FIELD(rep_power_battery_t, temperature_deci_c),
    FIELD(rep_power_battery_t, sampled_us),
    (uint32_t)sizeof(rep_power_battery_event_t),
    FIELD(rep_power_battery_event_t, current_ma),
    (uint32_t)sizeof(rep_power_service_v1_t),
    FIELD(rep_power_service_v1_t, subscribe),
    FIELD(rep_power_service_v1_t, renew_lease),
    (uint32_t)sizeof(rep_power_lease_end_t),
    FIELD(rep_power_lease_end_t, reason),
    (uint32_t)sizeof(rep_display_info_t),
    FIELD(rep_display_info_t, visible_radius),
    FIELD(rep_display_info_t, formats),
    FIELD(rep_display_info_t, flags),
    (uint32_t)sizeof(rep_display_state_t),
    FIELD(rep_display_state_t, state),
    FIELD(rep_display_state_t, flags),
    FIELD(rep_display_state_t, changed_us),
    (uint32_t)sizeof(rep_display_state_event_t),
    FIELD(rep_display_state_event_t, flags),
    (uint32_t)sizeof(rep_display_service_v1_t),
    FIELD(rep_display_service_v1_t, subscribe),
};
