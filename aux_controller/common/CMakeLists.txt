cmake_minimum_required(VERSION 3.20)

# Aux firmware common code: pure C++20, target-independent (see README.md).
# Built here as a static library for the native tests; the aux targets
# (Phase 6 onward) build the same sources.

set(DRIVELINK_AUX_COMMON_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/src/board.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/channel_bank.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/configure_check.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/link_slave.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/transfer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/watchdog.cpp
)

add_library(drivelink_aux_common STATIC ${DRIVELINK_AUX_COMMON_SOURCES})
add_library(drivelink::aux_common ALIAS drivelink_aux_common)
target_include_directories(drivelink_aux_common PUBLIC ${CMAKE_CURRENT_LIST_DIR}/include)
target_link_libraries(drivelink_aux_common PUBLIC drivelink_protocol)
target_compile_features(drivelink_aux_common PUBLIC cxx_std_20)
set_target_properties(drivelink_aux_common PROPERTIES CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(drivelink_aux_common PRIVATE -Wall -Wextra -Wconversion -Wshadow)
endif()
