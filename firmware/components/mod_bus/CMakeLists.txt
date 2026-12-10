# Native tests and vdev build bus.sim from their own CMake lists.
idf_component_register(SRCS "src/idf/bus_spi.cpp" "src/idf/bus_i2c.cpp"
                       INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "priv_include"
                       REQUIRES core protocol
                       PRIV_REQUIRES core_os esp_driver_gpio esp_driver_i2c esp_driver_spi
                                     esp_rom esp_timer rtos_util)
