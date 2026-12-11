set(aux_link_sources
    "src/engine.cpp" "src/module.cpp" "src/backends.cpp" "src/aux_types.cpp" "src/aux_controller.cpp")

set(aux_claims_include "${CMAKE_CURRENT_LIST_DIR}/../../../aux_controller/common/include")

if(ESP_PLATFORM)
    idf_component_register(SRCS ${aux_link_sources} INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "${aux_claims_include}"
        REQUIRES core core_os protocol hwcaps mod_bus mod_motor mod_servo)
else()
    add_library(drivelink_mod_aux_link STATIC ${aux_link_sources})
    target_include_directories(drivelink_mod_aux_link PUBLIC "include" PRIVATE "${aux_claims_include}")
    target_link_libraries(drivelink_mod_aux_link PUBLIC
        drivelink_core drivelink_mod_bus drivelink_mod_motor drivelink_mod_servo)
endif()
