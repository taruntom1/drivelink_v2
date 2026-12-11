cmake_minimum_required(VERSION 3.20)

# Aux firmware common code: pure C++20, target-independent (see README.md).
#
#   - Under ESP-IDF this directory is a component (the S3 aux target adds it
#     through EXTRA_COMPONENT_DIRS), as protocol/ is.
#   - Otherwise it is a static library for the native tests.

set(DRIVELINK_AUX_COMMON_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/src/board.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/channel_bank.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/closed_loop.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/configure_check.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/link_slave.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/watchdog.cpp
)

if(ESP_PLATFORM)
    idf_component_register(
        SRCS ${DRIVELINK_AUX_COMMON_SOURCES}
        INCLUDE_DIRS "include"
        REQUIRES protocol hwcaps cascade velocity_estimator
    )
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wconversion -Wshadow)
    return()
endif()

set(COMPONENTS_DIR ${CMAKE_CURRENT_LIST_DIR}/../../firmware/components)
add_library(drivelink_motor_control STATIC
    ${COMPONENTS_DIR}/cascade/src/cascade.cpp
    ${COMPONENTS_DIR}/velocity_estimator/src/velocity_estimator.cpp
)
target_include_directories(drivelink_motor_control PUBLIC
    ${COMPONENTS_DIR}/cascade/include
    ${COMPONENTS_DIR}/pid/include
    ${COMPONENTS_DIR}/velocity_estimator/include
)
target_compile_features(drivelink_motor_control PUBLIC cxx_std_20)

add_library(drivelink_aux_common STATIC ${DRIVELINK_AUX_COMMON_SOURCES})
add_library(drivelink::aux_common ALIAS drivelink_aux_common)
target_include_directories(drivelink_aux_common PUBLIC ${CMAKE_CURRENT_LIST_DIR}/include)
target_link_libraries(drivelink_aux_common PUBLIC drivelink_protocol drivelink::hwcaps drivelink_motor_control)
target_compile_features(drivelink_aux_common PUBLIC cxx_std_20)
set_target_properties(drivelink_aux_common PROPERTIES CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(drivelink_aux_common PRIVATE -Wall -Wextra -Wconversion -Wshadow)
endif()
