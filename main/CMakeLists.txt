idf_component_register(
    SRCS "main.c" "pi30.c" "sc16is752.c" "wifi.c" "mqtt_link.c"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_spi esp_timer esp_wifi esp_netif esp_event nvs_flash mqtt
)
