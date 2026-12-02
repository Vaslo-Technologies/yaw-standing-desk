idf_component_register(
    SRCS "hat_light.cpp" "hat_light_logic.c"
    INCLUDE_DIRS "include"
    REQUIRES hat_dimmer hatbus_proto
    PRIV_REQUIRES nvs_flash
)
