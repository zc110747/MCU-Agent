idf_component_register(
    SRCS "at_sys.c"
    INCLUDE_DIRS "include"
    REQUIRES at_core cfg_store host_port
    PRIV_REQUIRES freertos log heap
)
