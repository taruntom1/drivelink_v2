idf_component_register(
    SRCS "spike_main.cpp" "spi_master.cpp" "spi_slave.cpp" "i2c_test.cpp" "i2c_ll_slave.cpp"
    INCLUDE_DIRS "."
    REQUIRES protocol rtos_util esp_driver_spi esp_driver_i2c esp_driver_gpio esp_driver_uart
             vfs esp_timer app_update esp_app_format esp_hw_support esp_rom
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra)
