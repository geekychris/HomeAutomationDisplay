idf_component_register(SRCS "hub.c" "hub_web.c" "ota.c" "alert.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES board netcfg nvs_flash json esp_http_server esp_app_format app_update esp_http_client esp_timer mbedtls espcoredump spi_flash
                                     espressif__esp_websocket_client espressif__mdns)
