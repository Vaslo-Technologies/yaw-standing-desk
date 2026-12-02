idf_component_register(
    SRCS "hat_dimmer.c" "hat_dimmer_curve.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_ledc
    PRIV_REQUIRES esp_timer
)
