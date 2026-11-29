idf_component_register(SRCS "src/servo_pwm.cpp"
                            "src/idf/servo_hw_idf.cpp"
    INCLUDE_DIRS "include"
    REQUIRES core core_os protocol
    PRIV_REQUIRES servo_hal)
