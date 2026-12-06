idf_component_register(
    SRCS "main.c" "modbus.c" "pzem.c" "pzem_bus.c"
    INCLUDE_DIRS "."
    REQUIRES node esp_driver_uart esp_driver_gpio esp_timer
)
