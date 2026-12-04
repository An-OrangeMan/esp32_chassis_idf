idf_component_register(SRCS "main.c" "servo.c" "drive.c" "net.c" "command.c" "remote.c" "web.c"
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES "index.html"
                       PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_timer esp_wifi
                                     esp_netif esp_event nvs_flash lwip esp_http_server esp_hw_support)
