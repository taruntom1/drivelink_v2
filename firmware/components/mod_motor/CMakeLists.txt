set(motor_sources "src/controller.cpp" "src/pwm_dir.cpp" "src/quadrature.cpp" "src/hardware_types.cpp")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${motor_sources} INCLUDE_DIRS "include"
        REQUIRES core core_os protocol pid cascade velocity_estimator)
else()
    add_library(drivelink_mod_motor STATIC ${motor_sources})
    target_include_directories(drivelink_mod_motor PUBLIC "include")
    target_link_libraries(drivelink_mod_motor PUBLIC drivelink_core drivelink_motor_control)
endif()
