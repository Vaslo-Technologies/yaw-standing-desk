idf_component_register(
    SRCS "hat_motor.cpp"
    INCLUDE_DIRS "include"
    REQUIRES driver esp_driver_ledc esp_common hat_drv8873
)
