idf_component_register(SRCS "main.cpp" "app_descriptor.cpp"
                    INCLUDE_DIRS "."
                    REQUIRES uart_comm mod_imu_bno055 diag core core_os protocol mod_mock mod_motor mod_servo
                             mod_bus mod_aux_link bus_master_idf module_adapters_idf hwcaps)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u drivelink_app_descriptor" "-Wl,--wrap=esp_panic_handler")
