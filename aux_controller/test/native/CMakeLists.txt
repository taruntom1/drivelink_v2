cmake_minimum_required(VERSION 3.20)

# Native tests of the aux firmware common code (the `aux-native` check):
# C++20 without extensions, as the aux targets build it, and warnings as
# errors.
#
#   cmake -S aux_controller/test/native -B aux_controller/test/native/build -G Ninja
#   cmake --build aux_controller/test/native/build
#   ctest --test-dir aux_controller/test/native/build --output-on-failure

project(drivelink_aux_native_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(REPO_DIR ${CMAKE_CURRENT_LIST_DIR}/../../..)

add_subdirectory(${REPO_DIR}/protocol ${CMAKE_CURRENT_BINARY_DIR}/protocol)
target_compile_options(drivelink_protocol PRIVATE -Werror)
add_subdirectory(${REPO_DIR}/aux_controller/common ${CMAKE_CURRENT_BINARY_DIR}/common)
target_compile_options(drivelink_aux_common PRIVATE -Werror)
add_subdirectory(${REPO_DIR}/aux_controller/test/support ${CMAKE_CURRENT_BINARY_DIR}/support)
target_compile_options(drivelink_aux_test_support PRIVATE -Werror)

add_executable(aux_native_tests
    tests/test_main.cpp
    tests/test_board.cpp
    tests/test_configure_check.cpp
    tests/test_watchdog.cpp
    tests/test_channel_bank.cpp
    tests/test_link_slave.cpp
    tests/test_conformance.cpp
    tests/test_s3_target.cpp
)
# The S3 target's pure headers and board files, and DriveLink's own S3 pin
# policy (a pure header in core) to check the board files against.
target_include_directories(aux_native_tests PRIVATE
    tests
    ${REPO_DIR}/firmware/test/native/third_party/doctest
    ${REPO_DIR}/aux_controller/targets/esp32s3/include
    ${REPO_DIR}/aux_controller/targets/esp32s3
    ${REPO_DIR}/firmware/components/core/include
)
target_link_libraries(aux_native_tests PRIVATE drivelink::aux_test_support)
target_compile_options(aux_native_tests PRIVATE -Wall -Wextra -Werror)

enable_testing()
add_test(NAME aux_native_tests COMMAND aux_native_tests)
