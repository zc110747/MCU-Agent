idf_component_register(
    SRCS "host_uart.c"
    INCLUDE_DIRS "include"
    REQUIRES at_core
    PRIV_REQUIRES freertos esp_driver_uart log
)
