set(aux_link_sources
    "src/engine.cpp" "src/module.cpp" "src/backends.cpp" "src/aux_types.cpp" "src/aux_controller.cpp")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${aux_link_sources} INCLUDE_DIRS "include"
        REQUIRES core core_os protocol mod_bus mod_motor mod_servo)
else()
    add_library(drivelink_mod_aux_link STATIC ${aux_link_sources})
    target_include_directories(drivelink_mod_aux_link PUBLIC "include")
    target_link_libraries(drivelink_mod_aux_link PUBLIC
        drivelink_core drivelink_mod_bus drivelink_mod_motor drivelink_mod_servo)
endif()
