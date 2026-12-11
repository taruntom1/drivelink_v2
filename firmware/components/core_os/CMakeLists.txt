# Select a backend by source and include directory.
if(NOT ESP_PLATFORM)
    add_library(drivelink_core_os STATIC
        "backend/native/src/core_os_native.cpp"
        "backend/native/src/kv_store_native.cpp"
        "backend/native/src/native_file.cpp"
        "backend/native/src/ota_native.cpp"
        "backend/native/src/periodic_timer_native.cpp"
        "backend/native/src/realtime_native.cpp")
    target_include_directories(drivelink_core_os PUBLIC "include" "backend/native/include"
        PRIVATE "../diag/priv_include")
    find_package(Threads REQUIRED)
    target_link_libraries(drivelink_core_os PUBLIC drivelink::protocol Threads::Threads PRIVATE drivelink_diag)
    target_compile_features(drivelink_core_os PUBLIC cxx_std_23)
    return()
endif()

set(idf_backend "../../platforms/esp_idf/core_os")
idf_component_register(
    SRCS "${idf_backend}/src/core_os_idf.cpp"
         "${idf_backend}/src/device_identity.cpp"
         "${idf_backend}/src/ota_idf.cpp"
         "${idf_backend}/src/kv_store_idf.cpp"
         "${idf_backend}/src/periodic_task_idf.cpp"
         "${idf_backend}/src/periodic_timer_idf.cpp"
         "${idf_backend}/src/system_diagnostics_idf.cpp"
         "backend/freertos/src/sync.cpp"
    INCLUDE_DIRS "include" "backend/freertos/include" "${idf_backend}/include"
    REQUIRES freertos rtos_util protocol esp_timer
    # esp_psram: the capture ring (F7a). Required here so the minimal firmware
    # build (COMPONENTS main ...) builds it and loads its SPIRAM Kconfig.
    PRIV_REQUIRES diag log nvs_flash esp_system esp_psram app_update esp_app_format esp_hw_support bootloader_support xtensa
)
