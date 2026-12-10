idf_component_register(
    SRCS "app_main.cpp"
         "i2c_slave.cpp"
         "link_runner.cpp"
         "s3_hal.cpp"
         "spi_slave.cpp"
         "stats.cpp"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "../include" ".."
    REQUIRES common protocol motor_hal rotary_encoder_hal servo_hal rtos_util
             esp_driver_gpio esp_driver_spi esp_timer esp_hw_support esp_rom esp_system
             esp_app_format log
)
