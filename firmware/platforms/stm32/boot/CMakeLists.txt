cmake_minimum_required(VERSION 3.20)

add_library(drivelink_stm32_boot STATIC
    src/app_vector.cpp
    src/handoff.cpp
    src/led_code.cpp
)

target_include_directories(drivelink_stm32_boot PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/include
)

target_compile_features(drivelink_stm32_boot PUBLIC cxx_std_20)
set_target_properties(drivelink_stm32_boot PROPERTIES
    CXX_EXTENSIONS OFF
)
target_compile_options(drivelink_stm32_boot PRIVATE -Wall -Wextra -Werror)
