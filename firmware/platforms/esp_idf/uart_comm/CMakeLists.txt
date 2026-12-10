idf_component_register(
    SRCS "src/uart_transport.cpp"
    INCLUDE_DIRS "include"
    REQUIRES link
    PRIV_REQUIRES esp_driver_uart freertos log
)
