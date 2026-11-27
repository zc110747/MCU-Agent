idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS ""
    REQUIRES at_core host_port cfg_store at_wifi at_net at_sys board
    PRIV_REQUIRES freertos log
)
