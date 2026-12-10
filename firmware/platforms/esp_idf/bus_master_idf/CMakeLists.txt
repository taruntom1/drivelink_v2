idf_component_register(SRCS "src/gpio.cpp" "src/i2c.cpp" "src/spi.cpp"
                       REQUIRES bus_master
                       PRIV_REQUIRES core_os protocol esp_driver_gpio esp_driver_i2c
                                     esp_driver_spi esp_rom esp_timer rtos_util)
