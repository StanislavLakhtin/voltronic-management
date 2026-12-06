idf_component_register(
    SRCS "main.c" "pi30.c" "sc16is752.c" "ha_discovery.c" "port.c"
    INCLUDE_DIRS "."
    REQUIRES node esp_driver_spi esp_driver_uart esp_timer
)
