idf_component_register(SRCS "display.c" "dashboard.c" "wifi_setup.c" "ui.c" "calc.c" "speaker.c" "clock.c" "messages.c" "calendar.c" "todo.c" "signs.c" "player.c" "glance.c" INCLUDE_DIRS "include"
                       REQUIRES lvgl__lvgl
                       PRIV_REQUIRES esp_driver_gpio esp_http_server json nvs_flash netcfg hub board espressif__esp_lvgl_port)
