idf_component_register(
    SRCS "at_net.c"
    INCLUDE_DIRS "include"
    REQUIRES at_core at_wifi cfg_store host_port
    PRIV_REQUIRES freertos lwip log
)
