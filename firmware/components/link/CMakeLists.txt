if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/link.cpp"
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "../core_os/include"
        PRIV_REQUIRES protocol rtos_util
    )
else()
    add_library(drivelink_link STATIC "src/link.cpp")
    target_include_directories(drivelink_link PUBLIC "include" PRIVATE "../core_os/include")
    target_link_libraries(drivelink_link PRIVATE drivelink::protocol drivelink_rtos_util)
    target_compile_features(drivelink_link PUBLIC cxx_std_20)
endif()
