# The ESP32-S3 aux controller firmware (README.md). Build it from this
# directory: idf.py build (the SPI devkit board), or the I2C board with
#   idf.py -B build/i2c -D SDKCONFIG=build/i2c/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.board_i2c" build
cmake_minimum_required(VERSION 3.16)

# The aux link (protocol/), the aux common code, and the firmware's own
# hardware drivers and task helpers, all pure of DriveLink's core.
set(DRIVELINK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(EXTRA_COMPONENT_DIRS
    "${DRIVELINK_ROOT}/protocol"
    "${DRIVELINK_ROOT}/hwcaps"
    "${DRIVELINK_ROOT}/aux_controller/common"
    "${DRIVELINK_ROOT}/firmware/components/cascade"
    "${DRIVELINK_ROOT}/firmware/components/pid"
    "${DRIVELINK_ROOT}/firmware/components/velocity_estimator"
    "${DRIVELINK_ROOT}/firmware/platforms/esp_idf/motor_hal"
    "${DRIVELINK_ROOT}/firmware/platforms/esp_idf/rotary_encoder_hal"
    "${DRIVELINK_ROOT}/firmware/platforms/esp_idf/servo_hal"
    "${DRIVELINK_ROOT}/firmware/components/rtos_util"
)
# Build only main and what it REQUIRES.
set(COMPONENTS main)

# The app version (esp_app_desc_t.version, reported in HELLO) comes from the
# root VERSION file.
include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/DriveLinkVersion.cmake)
if(NOT DEFINED PROJECT_VER)
    set(PROJECT_VER "${DRIVELINK_VERSION_FULL}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(drivelink_aux_s3)
