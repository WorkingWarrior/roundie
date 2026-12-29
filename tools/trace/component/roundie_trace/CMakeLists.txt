# Diagnostic builds only (-DROUNDIE_TRACE=ON, docs/performance-tracing.md):
# pulls SEGGER SystemView in through its manifest, names its encoder and
# implements the marks of roundie_trace.h.
idf_component_register(SRCS "roundie_trace.c"
                       PRIV_REQUIRES esp_trace espressif__esp_sysview roundie_platform
                       WHOLE_ARCHIVE TRUE)
