idf_component_register(
    SRCS "main.cpp" "hatbus_link.cpp" "startup_heap.c"
    INCLUDE_DIRS "."
    REQUIRES hat_drv8873 hat_ipropi hat_motor hat_encoder hatbus_proto hat_net hat_light driver esp_driver_gpio esp_driver_ledc esp_driver_pcnt esp_driver_uart esp_adc esp_timer esp_app_format esp_system heap led_strip nvs_flash
)
