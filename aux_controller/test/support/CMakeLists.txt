cmake_minimum_required(VERSION 3.20)

# Test-only support library shared by aux_controller/test/native and (Phase 5)
# firmware/test/native: FakeBus, FakeHal and test board fixtures. Keeps
# aux_controller/common strictly embedded-only.

add_library(drivelink_aux_test_support STATIC
    ${CMAKE_CURRENT_LIST_DIR}/src/fake_bus.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/fake_hal.cpp
)
add_library(drivelink::aux_test_support ALIAS drivelink_aux_test_support)
target_include_directories(drivelink_aux_test_support PUBLIC ${CMAKE_CURRENT_LIST_DIR}/include)
target_link_libraries(drivelink_aux_test_support PUBLIC drivelink::aux_common)
target_compile_features(drivelink_aux_test_support PUBLIC cxx_std_20)
set_target_properties(drivelink_aux_test_support PROPERTIES CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(drivelink_aux_test_support PRIVATE -Wall -Wextra -Wconversion -Wshadow)
endif()
