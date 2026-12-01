idf_component_register(
    SRCS "main.c" "pi30.c" "sc16is752.c" "wifi.c" "mqtt_link.c" "ha_discovery.c" "port.c" "settings.c" "remote_console.c" "firmware.c"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_spi esp_driver_uart esp_timer esp_wifi esp_netif esp_event nvs_flash mqtt app_update esp_https_ota esp_http_client esp_app_format
)
