if(NOT ESP_PLATFORM)
    add_library(drivelink_rtos_util STATIC "../core_os/backend/native/src/rtos_native.cpp")
    target_include_directories(drivelink_rtos_util PUBLIC
        "include" "../core_os/backend/native/include")
    target_compile_features(drivelink_rtos_util PUBLIC cxx_std_20)
    find_package(Threads REQUIRED)
    target_link_libraries(drivelink_rtos_util PUBLIC Threads::Threads)
    return()
endif()

set(idf_backend "../../platforms/esp_idf/rtos_util")
set(freertos_backend "../core_os/backend/freertos")
idf_component_register(
    SRCS "${freertos_backend}/src/stoppable_task.cpp"
         "${freertos_backend}/src/rtos_sync.cpp"
         "${idf_backend}/src/task_platform.cpp"
         "${idf_backend}/src/task_timer.cpp"
         "${idf_backend}/../core_os/src/clock.cpp"
    INCLUDE_DIRS "include" "${idf_backend}/include" "${freertos_backend}/include"
    PRIV_INCLUDE_DIRS "../core_os/include"
    REQUIRES freertos esp_common esp_timer
    PRIV_REQUIRES log
)
