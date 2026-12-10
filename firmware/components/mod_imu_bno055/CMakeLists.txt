set(imu_sources "src/state.cpp" "src/driver.cpp" "src/module.cpp")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${imu_sources} INCLUDE_DIRS "include"
        REQUIRES core core_os protocol PRIV_REQUIRES mod_bus)
else()
    add_library(drivelink_mod_imu_bno055 STATIC ${imu_sources})
    target_include_directories(drivelink_mod_imu_bno055 PUBLIC "include")
    target_link_libraries(drivelink_mod_imu_bno055 PUBLIC drivelink_core PRIVATE drivelink_mod_bus)
endif()
