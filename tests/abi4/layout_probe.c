/* Layout probe for the ABI 4 foundation draft. Compiled, never run: the
 * numbers below land in a dedicated section that check_abi4_layout.py
 * extracts with objcopy, so cross toolchains need no target to execute. */
#include "rep4_foundation_draft.h"

#define FIELD(type, member) (uint32_t)offsetof(type, member)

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
    FIELD(rep_core_v1_t, handle_close),
    (uint32_t)sizeof(rep_descriptor_v4_t),
    FIELD(rep_descriptor_v4_t, on_event),
    FIELD(rep_descriptor_v4_t, destroy),
};
