idf_component_register(SRCS "format.c" "resources.c" "resource_read.c" "manager.c"
    INCLUDE_DIRS "include" PRIV_REQUIRES mbedtls roundie_elf roundie_storage)
