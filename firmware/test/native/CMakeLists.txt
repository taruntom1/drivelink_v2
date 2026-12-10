cmake_minimum_required(VERSION 3.20)

# Native unit tests: everything that builds without ESP-IDF, run on the host.
#   - the protocol/ library (CRC, framing, frame scanner, wire codec, the
#     generated definitions; its tests are protocol/test)
#   - core_os's native backend and the pure core (registry, bind API, values,
#     loops, the param service, the layout, NVS persistence, safe mode and the
#     boot), with the generator's fixture types as test module types
#   - time v1, diag and its slot table, the PID and the velocity estimator
#   - the aux link node (mod_aux_link) and bus.sim (mod_bus), against the aux
#     firmware's common code (aux_controller/common) and its test support
# Non-core sources may include two IDF headers; shim/ provides them
# (sdkconfig.h, esp_log.h). The core includes neither.
#
#   cmake -S firmware/test/native -B firmware/test/native/build -G Ninja
#   cmake --build firmware/test/native/build
#   ctest --test-dir firmware/test/native/build --output-on-failure

project(drivelink_native_tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON) # gnu++23, matching IDF's gnu++2b

set(COMPONENTS_DIR ${CMAKE_CURRENT_LIST_DIR}/../../components)
set(PROTOCOL_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../protocol)
set(HWCAPS_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../hwcaps)

include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/DriveLinkVersion.cmake)

find_package(Threads REQUIRED)

# The pure wire library, built as the ordinary host library. Warnings are
# errors here, like for the firmware sources below.
add_subdirectory(${PROTOCOL_DIR} ${CMAKE_CURRENT_BINARY_DIR}/protocol)
target_compile_options(drivelink_protocol PRIVATE -Werror)

# Pure C++20 hardware capabilities library.
add_subdirectory(${HWCAPS_DIR} ${CMAKE_CURRENT_BINARY_DIR}/hwcaps)
target_compile_options(drivelink_hwcaps PRIVATE -Werror)

# The aux firmware's common code and its test support (FakeBus, FakeHal, the
# test boards): DriveLink's aux link node runs against the real aux side.
# bus.sim hosts aux_common too.
set(AUX_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../aux_controller)
add_subdirectory(${AUX_DIR}/common ${CMAKE_CURRENT_BINARY_DIR}/aux_common)
target_compile_options(drivelink_aux_common PRIVATE -Werror)
add_subdirectory(${AUX_DIR}/test/support ${CMAKE_CURRENT_BINARY_DIR}/aux_test_support)
target_compile_options(drivelink_aux_test_support PRIVATE -Werror)

# core_os, native backend (backend/native), and the pure core: every core
# source except src/idf/, which reads Kconfig.
set(CORE_SOURCES
    ${COMPONENTS_DIR}/core_os/backend/native/src/ota_native.cpp
    ${COMPONENTS_DIR}/core/src/ota_service.cpp
    ${COMPONENTS_DIR}/core_os/backend/native/src/realtime_native.cpp
    ${COMPONENTS_DIR}/core_os/backend/native/src/core_os_native.cpp
    ${COMPONENTS_DIR}/core_os/backend/native/src/periodic_timer_native.cpp
    ${COMPONENTS_DIR}/core_os/backend/native/src/kv_store_native.cpp
    ${COMPONENTS_DIR}/core_os/backend/native/src/native_file.cpp
    ${COMPONENTS_DIR}/core/src/config_blob.cpp
    ${COMPONENTS_DIR}/core/src/capture_service.cpp
    ${COMPONENTS_DIR}/core/src/testgen_service.cpp
    ${COMPONENTS_DIR}/core/src/command_service.cpp
    ${COMPONENTS_DIR}/core/src/group_service.cpp
    ${COMPONENTS_DIR}/core/src/source_service.cpp
    ${COMPONENTS_DIR}/mod_mock/src/modules.cpp
    ${COMPONENTS_DIR}/mod_motor/src/controller.cpp
    ${COMPONENTS_DIR}/mod_motor/src/pwm_dir.cpp
    ${COMPONENTS_DIR}/mod_motor/src/quadrature.cpp
    ${COMPONENTS_DIR}/mod_servo/src/servo_pwm.cpp
    ${COMPONENTS_DIR}/mod_imu_bno055/src/state.cpp
    ${COMPONENTS_DIR}/mod_imu_bno055/src/driver.cpp
    ${COMPONENTS_DIR}/mod_imu_bno055/src/module.cpp
    ${COMPONENTS_DIR}/mod_motor/src/hardware_types.cpp
    ${COMPONENTS_DIR}/core/src/core.cpp
    ${COMPONENTS_DIR}/core/src/safety.cpp
    ${COMPONENTS_DIR}/core/src/crc32.cpp
    ${COMPONENTS_DIR}/core/src/instance.cpp
    ${COMPONENTS_DIR}/core/src/layout_validation.cpp
    ${COMPONENTS_DIR}/core/src/loop_instance.cpp
    ${COMPONENTS_DIR}/core/src/loop.cpp
    ${COMPONENTS_DIR}/core/src/param_service.cpp
    ${COMPONENTS_DIR}/core/src/pending_layout.cpp
    ${COMPONENTS_DIR}/core/src/boot.cpp
    ${COMPONENTS_DIR}/core/src/link_service.cpp
    ${COMPONENTS_DIR}/core/src/link_settings.cpp
    ${COMPONENTS_DIR}/core/src/persistence.cpp
    ${COMPONENTS_DIR}/core/src/ram_estimate.cpp
    ${COMPONENTS_DIR}/core/src/registry.cpp
    ${COMPONENTS_DIR}/core/src/value.cpp
    ${COMPONENTS_DIR}/core/src/wiring_order.cpp
)

# Pure sources of other firmware components under test. Add a file here only
# if it builds without ESP-IDF (beyond the shims).
set(FIRMWARE_SOURCES
    ${COMPONENTS_DIR}/diag/src/diag_protocol.cpp
    ${COMPONENTS_DIR}/diag/src/diag_table.cpp
    ${COMPONENTS_DIR}/mod_aux_link/src/engine.cpp
    ${COMPONENTS_DIR}/mod_aux_link/src/module.cpp
    ${COMPONENTS_DIR}/mod_aux_link/src/backends.cpp
    ${COMPONENTS_DIR}/mod_aux_link/src/aux_types.cpp
    ${COMPONENTS_DIR}/mod_aux_link/src/aux_controller.cpp
    ${COMPONENTS_DIR}/mod_aux_link/src/native/reset_line_native.cpp
    ${COMPONENTS_DIR}/mod_bus/src/sim/bus_sim.cpp
)

# Generator fixtures: the generator runs on tools/gen/tests/fixtures at build
# time. test_defs.cpp includes the type headers it writes, and the core tests
# use the fixture types as test module types. That proves the generated
# headers compile with -Werror, and nothing extra is checked in. (The fixture
# type_system.hpp is written too but never included: the core uses the real
# one, through drivelink/protocol/gen/.)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(GEN_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../tools/gen)
set(GEN_FIXTURE_DEFS ${GEN_DIR}/tests/fixtures)
set(GEN_FIXTURE_ROOT ${CMAKE_CURRENT_BINARY_DIR}/gen_fixture)
set(GEN_FIXTURE_INCLUDE ${GEN_FIXTURE_ROOT}/protocol/include/drivelink/protocol/gen)
set(GEN_FIXTURE_HEADERS
    ${GEN_FIXTURE_INCLUDE}/type_fixture_full.hpp
    ${GEN_FIXTURE_INCLUDE}/type_fixture_sensor.hpp
    ${GEN_FIXTURE_INCLUDE}/type_actuator_fixture.hpp
    ${GEN_FIXTURE_INCLUDE}/type_feedback_fixture.hpp
    ${GEN_FIXTURE_INCLUDE}/type_fixture_wired.hpp
    ${GEN_FIXTURE_INCLUDE}/type_fixture_estop.hpp
)
file(GLOB GEN_SOURCES ${GEN_DIR}/*.py)
file(GLOB GEN_FIXTURE_FILES ${GEN_FIXTURE_DEFS}/*.yaml)
add_custom_command(
    OUTPUT ${GEN_FIXTURE_HEADERS}
    COMMAND ${Python3_EXECUTABLE} ${GEN_DIR}/gen.py --defs ${GEN_FIXTURE_DEFS} --out ${GEN_FIXTURE_ROOT}
    DEPENDS ${GEN_SOURCES} ${GEN_FIXTURE_FILES}
    COMMENT "Generating the test fixture headers"
    VERBATIM
)

set(TEST_SOURCES
    tests/test_main.cpp
    ${PROTOCOL_DIR}/test/test_crc.cpp
    ${PROTOCOL_DIR}/test/test_framing.cpp
    ${PROTOCOL_DIR}/test/test_scanner.cpp
    ${PROTOCOL_DIR}/test/test_wire_codec.cpp
    ${PROTOCOL_DIR}/test/test_time_codec.cpp
    ${PROTOCOL_DIR}/test/test_sha256.cpp
    ${PROTOCOL_DIR}/test/test_defs.cpp
    ${PROTOCOL_DIR}/test/test_link.cpp
    ${PROTOCOL_DIR}/test/test_aux_link_cyclic.cpp
    ${PROTOCOL_DIR}/test/test_aux_link_frame.cpp
    ${PROTOCOL_DIR}/test/test_aux_link_mailbox.cpp
    ${PROTOCOL_DIR}/test/test_aux_link_session.cpp
    ${PROTOCOL_DIR}/test/test_aux_link_transfer.cpp
    ${HWCAPS_DIR}/test/test_registry.cpp
    ${HWCAPS_DIR}/test/test_mcus.cpp
    ${HWCAPS_DIR}/test/test_checker.cpp
    tests/test_core_commands.cpp
    tests/test_core_ota.cpp
    tests/test_core_link.cpp
    tests/test_firmware_link.cpp
    tests/test_core_groups.cpp
    tests/test_core_capture.cpp
    tests/test_core_testgen.cpp
    tests/test_core_sources.cpp
    tests/test_core_safety.cpp
    tests/test_configurable_loops.cpp
    tests/test_core_os.cpp
    tests/test_core_registry.cpp
    tests/test_core_bind.cpp
    tests/test_core_value.cpp
    tests/test_core_params.cpp
    tests/test_core_loop.cpp
    tests/test_core_threaded.cpp
    tests/test_core_blob.cpp
    tests/test_core_persistence.cpp
    tests/test_core_layout.cpp
    tests/test_core_boot.cpp
    tests/test_core_safe_mode.cpp
    tests/test_core_system_settings.cpp
    tests/test_pid.cpp
    tests/test_motor_modules.cpp
    tests/test_motor_hardware.cpp
    tests/test_servo_module.cpp
    tests/test_imu_modules.cpp
    tests/fake_imu_bus.cpp
    tests/fake_motor_hw.cpp
    tests/fake_servo_hw.cpp
    tests/test_velocity_estimator.cpp
    tests/test_cascade.cpp
    tests/test_diag_protocol.cpp
    tests/test_diag_table.cpp
    tests/test_aux_link_engine.cpp
    tests/test_hardware_bus.cpp
    tests/test_aux_link_module.cpp
    tests/test_aux_conformance.cpp
    tests/test_aux_types.cpp
    tests/test_aux_types_module.cpp
)

add_subdirectory(${COMPONENTS_DIR}/rtos_util ${CMAKE_CURRENT_BINARY_DIR}/rtos_util)
target_compile_options(drivelink_rtos_util PRIVATE -Wall -Wextra -Werror)
add_subdirectory(${COMPONENTS_DIR}/link ${CMAKE_CURRENT_BINARY_DIR}/link)
target_compile_options(drivelink_link PRIVATE -Wall -Wextra -Werror)

add_executable(native_tests ${TEST_SOURCES} ${CORE_SOURCES} ${FIRMWARE_SOURCES} ${GEN_FIXTURE_HEADERS})
target_link_libraries(native_tests PRIVATE drivelink::protocol drivelink::hwcaps drivelink::aux_test_support
    drivelink_link drivelink_rtos_util Threads::Threads)

target_include_directories(native_tests PRIVATE
    shim
    ${COMPONENTS_DIR}/core_os/include
    ${COMPONENTS_DIR}/core_os/backend/native/include
    ${COMPONENTS_DIR}/core/include
    ${COMPONENTS_DIR}/mod_imu_bno055/include
    ${COMPONENTS_DIR}/mod_mock/include
    ${COMPONENTS_DIR}/mod_motor/include
    ${COMPONENTS_DIR}/mod_bus/include
    ${COMPONENTS_DIR}/mod_bus/priv_include
    ${COMPONENTS_DIR}/mod_aux_link/include
    ${COMPONENTS_DIR}/mod_aux_link/src/native
    ${COMPONENTS_DIR}/mod_bus/src/sim
    ${COMPONENTS_DIR}/mod_servo/include
    ${COMPONENTS_DIR}/pid/include
    ${COMPONENTS_DIR}/velocity_estimator/include
    ${COMPONENTS_DIR}/cascade/include
    ${COMPONENTS_DIR}/diag/include
    ${COMPONENTS_DIR}/diag/priv_include
    tests
)
# The generated fixture headers, written at build time.
target_include_directories(native_tests PRIVATE ${GEN_FIXTURE_INCLUDE})
# Third-party headers: no warnings from them.
target_include_directories(native_tests SYSTEM PRIVATE
    third_party/doctest
)

# Same warning set as the IDF build, and warnings are errors.
target_compile_options(native_tests PRIVATE
    -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Werror
)

target_link_options(native_tests PRIVATE -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc)

enable_testing()
add_test(NAME native_tests COMMAND native_tests)
