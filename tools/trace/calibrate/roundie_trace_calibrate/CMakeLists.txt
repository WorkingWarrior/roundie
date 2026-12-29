# Diagnostic builds only (-DROUNDIE_TRACE=ON or -DROUNDIE_CALIBRATE=ON,
# docs/performance-tracing.md): logs what the trace instrumentation and a
# few kernel primitives cost, on the firmware being measured.
idf_component_register(SRCS "calibrate.c"
                       PRIV_REQUIRES roundie_platform freertos log esp_hw_support esp_timer esp_system
                       WHOLE_ARCHIVE TRUE)
