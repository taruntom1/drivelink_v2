# core_os: thin OS adapters for the pure core. The API headers in include/
# are shared; the backend is picked by include dir and sources, never by
# #ifdef. The native backend is built by firmware/test/native/CMakeLists.txt.
set(idf_backend "../../platforms/esp_idf/core_os")
idf_component_register(
    SRCS "${idf_backend}/src/core_os_idf.cpp"
         "${idf_backend}/src/device_identity.cpp"
         "${idf_backend}/src/ota_idf.cpp"
         "${idf_backend}/src/kv_store_idf.cpp"
         "${idf_backend}/src/periodic_task_idf.cpp"
         "${idf_backend}/src/periodic_timer_idf.cpp"
         "backend/freertos/src/sync.cpp"
    INCLUDE_DIRS "include" "backend/freertos/include" "${idf_backend}/include"
    REQUIRES freertos rtos_util protocol esp_timer
    # esp_psram: the capture ring (F7a). Required here so the minimal firmware
    # build (COMPONENTS main ...) builds it and loads its SPIRAM Kconfig.
    PRIV_REQUIRES diag log nvs_flash esp_system esp_psram app_update esp_app_format esp_hw_support
)
