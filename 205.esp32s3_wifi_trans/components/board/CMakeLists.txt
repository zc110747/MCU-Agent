idf_component_register(
    SRCS "board.c"
    INCLUDE_DIRS "include"
    REQUIRES at_core at_wifi at_net cfg_store
    PRIV_REQUIRES freertos esp_driver_gpio esp_driver_rmt log
)
