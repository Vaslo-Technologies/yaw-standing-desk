idf_component_register(
    SRCS "net_bridge.cpp" "net_config.cpp" "net_wifi.cpp" "net_prov.cpp"
         "net_mqtt.cpp" "net_ota.cpp" "net_panel_ota.cpp" "net_log.cpp"
         "net_coproc.cpp" "net_console.cpp" "net_portal_form.cpp"
         "net_fault.cpp"
    INCLUDE_DIRS "include"
    REQUIRES hatbus_proto esp_partition
    PRIV_REQUIRES esp_wifi esp_netif esp_event esp_timer nvs_flash lwip mqtt json
                  esp_http_client esp_https_ota esp_http_server app_update
                  espcoredump mbedtls esp_app_format bootloader_support
                  espressif__esp_hosted espressif__mdns esp_driver_usb_serial_jtag
)
