set(servo_sources "src/servo_pwm.cpp")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${servo_sources} INCLUDE_DIRS "include" REQUIRES core core_os protocol)
else()
    add_library(drivelink_mod_servo STATIC ${servo_sources})
    target_include_directories(drivelink_mod_servo PUBLIC "include")
    target_link_libraries(drivelink_mod_servo PUBLIC drivelink_core)
endif()
