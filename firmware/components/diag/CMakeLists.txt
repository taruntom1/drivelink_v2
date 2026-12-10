set(diag_sources "src/diag_protocol.cpp" "src/diag_table.cpp")

if(ESP_PLATFORM)
    set(idf_backend "../../platforms/esp_idf/diag")
    idf_component_register(
        SRCS ${diag_sources} "${idf_backend}/src/diag.cpp" "${idf_backend}/src/diag_reporter.cpp"
        INCLUDE_DIRS "include" "${idf_backend}/include"
        PRIV_INCLUDE_DIRS "priv_include"
        REQUIRES protocol log
        PRIV_REQUIRES freertos link rtos_util esp_timer esp_system esp_app_format)
else()
    add_library(drivelink_diag STATIC ${diag_sources})
    target_include_directories(drivelink_diag PUBLIC "include" PRIVATE "priv_include")
    target_link_libraries(drivelink_diag PUBLIC drivelink::protocol)
    target_compile_features(drivelink_diag PUBLIC cxx_std_23)
endif()
