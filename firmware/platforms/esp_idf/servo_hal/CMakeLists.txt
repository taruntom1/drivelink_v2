idf_component_register(
    SRCS "src/esp_servo.cpp"
         "src/ledc_pool.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "priv_include"
    REQUIRES esp_driver_ledc esp_driver_gpio
)
