idf_component_register(
    SRCS "src/receiver.cpp" "src/module.cpp" "src/idf/uart_idf.cpp"
    INCLUDE_DIRS "include"
    REQUIRES core core_os protocol
    PRIV_REQUIRES esp_driver_gpio esp_driver_uart freertos)
