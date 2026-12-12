# What every node has, whatever its role: see include/node.h.
idf_component_register(
    SRCS "node.c" "settings.c" "wifi.c" "mqtt_link.c" "firmware.c" "remote_console.c" "discovery.c" "link_health.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_netif esp_event esp_timer nvs_flash mqtt app_update esp_https_ota esp_http_client esp_app_format
)
