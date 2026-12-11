# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# The shared firmware components, the pure wire library and the pure hardware
# capabilities library live outside this IDF project. Keep protocol first, as
# it was before the move.
get_filename_component(firmware_dir "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(EXTRA_COMPONENT_DIRS "${firmware_dir}/../protocol" "${firmware_dir}/../hwcaps" "${firmware_dir}/components"
                         "${firmware_dir}/platforms/esp_idf/uart_comm"
                         "${firmware_dir}/platforms/esp_idf/bus_master_idf"
                         "${firmware_dir}/platforms/esp_idf/module_adapters_idf"
                         "${firmware_dir}/platforms/esp_idf/motor_hal"
                         "${firmware_dir}/platforms/esp_idf/rotary_encoder_hal"
                         "${firmware_dir}/platforms/esp_idf/servo_hal")
# Build only main and what it REQUIRES, not every IDF component. A component
# must list each IDF component it uses in its REQUIRES or PRIV_REQUIRES.
# esp_vfs_console is named here because no component requires it: it brings in
# vfs and puts the console on the USB-Serial-JTAG driver. Without it the build
# still links, and stdout falls back to the ROM's output routine.
set(COMPONENTS main esp_vfs_console)

# The app version (esp_app_desc_t.version, GET_INFO's firmware_version) comes
# from the root VERSION file; bench_fw.py's -D PROJECT_VER override wins.
include("${firmware_dir}/../cmake/DriveLinkVersion.cmake")
if(NOT DEFINED PROJECT_VER)
    set(PROJECT_VER "${DRIVELINK_VERSION_FULL}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(drivelink_v2)

idf_build_get_property(idf_python PYTHON)
add_custom_command(TARGET gen_project_binary POST_BUILD
    COMMAND "${idf_python}" "${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/stamp_app_descriptor.py"
            "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.bin"
    VERBATIM)

# CONFIG_DIAG_CONSOLE_LOG=n: compile out every ESP_LOGx in the first-party
# components (components/, platforms/esp_idf/ and main/), not only the text part of the DIAG_*
# macros. ESP-IDF's own components keep CONFIG_LOG_DEFAULT_LEVEL.
if(NOT CONFIG_DIAG_CONSOLE_LOG)
    set(first_party_components "${firmware_dir}/components")
    set(first_party_platform "${firmware_dir}/platforms/esp_idf")
    set(first_party_main "${CMAKE_SOURCE_DIR}/main")
    idf_build_get_property(build_components BUILD_COMPONENTS)
    foreach(component ${build_components})
        idf_component_get_property(component_dir ${component} COMPONENT_DIR)
        # Not managed_components/: those are third-party.
        cmake_path(IS_PREFIX first_party_components "${component_dir}" NORMALIZE in_components)
        cmake_path(IS_PREFIX first_party_platform "${component_dir}" NORMALIZE in_platform)
        cmake_path(IS_PREFIX first_party_main "${component_dir}" NORMALIZE in_main)
        if(NOT in_components AND NOT in_platform AND NOT in_main)
            continue()
        endif()
        idf_component_get_property(component_lib ${component} COMPONENT_LIB)
        get_target_property(lib_type ${component_lib} TYPE)
        if(NOT lib_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_definitions(${component_lib} PRIVATE LOG_LOCAL_LEVEL=ESP_LOG_NONE)
        endif()
    endforeach()
endif()
