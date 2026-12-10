idf_component_register(
    SRCS "src/motor_hw_idf.cpp" "src/servo_hw_idf.cpp" "src/bus_idf.cpp" "src/reset_line_idf.cpp"
    PRIV_REQUIRES mod_motor mod_servo mod_imu_bno055 mod_aux_link mod_bus
                  motor_hal rotary_encoder_hal servo_hal bus_master_idf core core_os
                  protocol rtos_util freertos esp_driver_gpio log
    # The modules call these backend entry points. Carry their definitions
    # into the final link regardless of component archive order.
    WHOLE_ARCHIVE)
