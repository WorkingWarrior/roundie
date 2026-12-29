idf_component_register(SRCS "validate.c" "manager.c" "rep4_handles.c" "rep4_struct.c" "rep4_events.c" "rep4_core.c" "log_ring.c" "storage4.c" "power4.c" "power4_state.c" "power4_lease.c" "display4.c" "display4_state.c" "motion4.c" "input4.c" "input4_state.c" "draw4.c" "draw4_state.c" "ui4.c" "ui4_state.c" "random4.c" "random4_state.c" "deadline4.c" "deadline4_state.c" "audio4.c" "audio4_state.c" "audio_in4.c" "audio_in4_state.c" "motion4_state.c" "motion_sampler.c" "executor.c" "dispatch_hist.c" "idf/loader.c" "crash.c" "idf/crash_target.c" "idf/executor_stack.c"
    INCLUDE_DIRS "include" "../../include"
    PRIV_REQUIRES elf_loader esp_timer heap esp_system esp_mm esp_hw_support hal soc mbedtls xtensa roundie_app_ui roundie_storage roundie_audio roundie_platform)
# Panic hook of the retained crash record (idf/crash_target.c, M9).
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
