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
# Build only main, its REQUIRES chain, and esp_driver_usb_serial_jtag. Including
# esp_driver_usb_serial_jtag keeps CONFIG_USJ_ENABLE_USB_SERIAL_JTAG=y defined so
# esp_system/clk.c leaves built-in USB-JTAG powered on boot while esp_vfs_console
# stays excluded and vfs is omitted when the console is disabled.
set(COMPONENTS main esp_driver_usb_serial_jtag)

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
