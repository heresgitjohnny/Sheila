idf_component_register(
    SRCS "app.c" "audio.c" "board.c" "cognito.c" "display.c" "face.c" "net.c" "session.c"
         "sheila_art.c" "srp.c" "store.c" "talk.c" "text.c" "ui.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_spi esp_lcd
                  esp_timer esp_wifi esp_event esp_netif esp_http_client esp-tls mbedtls nvs_flash
                  nvs_sec_provider json esp_partition esp_psram lwip
                  lvgl esp_codec_dev esp_websocket_client)
