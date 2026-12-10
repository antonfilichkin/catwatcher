idf_component_register(
        SRCS "main.c" "rover.c" "camera.c" "light.c" "web.c"
        INCLUDE_DIRS "."
        EMBED_TXTFILES "panel.html"
        REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server app_update
                 esp_driver_i2c esp_driver_gpio esp_driver_ledc esp_timer esp_psram espcoredump
)
