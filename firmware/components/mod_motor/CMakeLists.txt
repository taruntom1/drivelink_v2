idf_component_register(SRCS "src/controller.cpp"
                            "src/pwm_dir.cpp" "src/quadrature.cpp" "src/hardware_types.cpp"
    INCLUDE_DIRS "include" REQUIRES core core_os protocol pid cascade velocity_estimator)
