idf_component_register(
    SRCS "hat_encoder.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_pcnt esp_driver_gpio esp_common
)
