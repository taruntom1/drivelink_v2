set(mock_sources "src/modules.cpp")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${mock_sources} INCLUDE_DIRS "include"
        REQUIRES core protocol mod_motor mod_imu_bno055 velocity_estimator)
else()
    add_library(drivelink_mod_mock STATIC ${mock_sources})
    target_include_directories(drivelink_mod_mock PUBLIC "include")
    target_link_libraries(drivelink_mod_mock PUBLIC drivelink_core
        PRIVATE drivelink_mod_motor drivelink_mod_imu_bno055)
endif()
