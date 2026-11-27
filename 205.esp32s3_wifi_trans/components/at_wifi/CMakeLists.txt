idf_component_register(
    SRCS "at_wifi.c"
    INCLUDE_DIRS "include"
    REQUIRES at_core cfg_store
    PRIV_REQUIRES freertos esp_wifi esp_netif esp_event esp_timer esp_hw_support lwip log
)
