cmake_minimum_required(VERSION 3.16)

# Pure C++20 hardware capabilities library: registry, generated MCU and board
# tables, and bounded allocation-free resource checker.
# No ESP-IDF, FreeRTOS, HAL, or OS dependency.

set(DRIVELINK_HWCAPS_SOURCES
    src/mcu.cpp
    src/checker.cpp
    mcus/mcu_esp32s3.cpp
    mcus/mcu_stm32f411ceux.cpp
    mcus/mcu_stm32h723vgtx.cpp
    boards/board_esp32s3_devkit.cpp
    boards/board_esp32s3_aux_devkit_spi.cpp
    boards/board_esp32s3_aux_devkit_i2c.cpp
    boards/board_weact_mini_stm32h723.cpp
)

if(ESP_PLATFORM)
    idf_component_register(
        SRCS ${DRIVELINK_HWCAPS_SOURCES}
        INCLUDE_DIRS "include"
    )
    return()
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/DriveLinkVersion.cmake)
project(drivelink_hwcaps VERSION ${DRIVELINK_VERSION} LANGUAGES CXX)

add_library(drivelink_hwcaps STATIC ${DRIVELINK_HWCAPS_SOURCES})
add_library(drivelink::hwcaps ALIAS drivelink_hwcaps)
target_include_directories(drivelink_hwcaps PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
set_target_properties(drivelink_hwcaps PROPERTIES EXPORT_NAME hwcaps POSITION_INDEPENDENT_CODE ON)
target_compile_features(drivelink_hwcaps PUBLIC cxx_std_20)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(drivelink_hwcaps PRIVATE -Wall -Wextra)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS drivelink_hwcaps EXPORT drivelinkHwcapsTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT drivelinkHwcapsTargets NAMESPACE drivelink:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/drivelink_hwcaps)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/drivelink_hwcapsConfig.cmake "include(\"\${CMAKE_CURRENT_LIST_DIR}/drivelinkHwcapsTargets.cmake\")\n")
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/drivelink_hwcapsConfigVersion.cmake VERSION ${DRIVELINK_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/drivelink_hwcapsConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/drivelink_hwcapsConfigVersion.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/drivelink_hwcaps)
