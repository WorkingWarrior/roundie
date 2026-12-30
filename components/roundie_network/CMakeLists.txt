set(sources "policy.c" "credentials.c" "command.c")
if(CONFIG_ROUNDIE_NETWORK)
    list(APPEND sources "idf/service.c")
endif()
idf_component_register(SRCS ${sources}
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_wifi esp_netif esp_event esp_timer nvs_flash log freertos)
