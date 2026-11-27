idf_component_register(
    SRCS "at_core.c" "at_out.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES freertos esp_timer log
)
