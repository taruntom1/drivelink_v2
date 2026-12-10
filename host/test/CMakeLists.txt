set(Python3_FIND_STRATEGY LOCATION)
set(Python3_FIND_REGISTRY LAST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(host_tests test_host.cpp test_time.cpp test_tuning.cpp test_ota.cpp test_model.cpp test_ports.cpp test_link.cpp test_agent_wire.cpp test_discovery.cpp)
target_sources(host_tests PRIVATE test_config.cpp test_config_yaml.cpp)
target_include_directories(host_tests SYSTEM PRIVATE ../../firmware/test/native/third_party/doctest)
target_link_libraries(host_tests PRIVATE drivelink drivelink_asio drivelink_native_core
  drivelink_config_yaml nlohmann_json::nlohmann_json)
add_test(NAME host-unit COMMAND host_tests)
set_tests_properties(host-unit PROPERTIES TIMEOUT 30)
add_test(NAME host-bench-lib COMMAND ${Python3_EXECUTABLE} -m unittest discover -s bench/tests -t .)
set_tests_properties(host-bench-lib PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} TIMEOUT 30)
add_test(NAME host-hil-harness-unit
  COMMAND ${Python3_EXECUTABLE} -m pytest
    -c ${CMAKE_CURRENT_SOURCE_DIR}/hil/pytest.ini
    ${CMAKE_CURRENT_SOURCE_DIR}/hil/tests)
set_tests_properties(host-hil-harness-unit PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} TIMEOUT 60)
add_test(NAME host-integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/integration.py --cli $<TARGET_FILE:drivelink-cli> --vdev $<TARGET_FILE:drivelink-vdev>)
set_tests_properties(host-integration PROPERTIES TIMEOUT 180
  ENVIRONMENT "DRIVELINK_EXPECTED_VDEV_VERSION=${DRIVELINK_VERSION}-vdev;DRIVELINK_EXPECTED_VDEV_BUILD_ID=${DRIVELINK_VDEV_RESOLVED_BUILD_ID}")

add_test(NAME host-cli-golden COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cli_golden.py --cli $<TARGET_FILE:drivelink-cli> --vdev $<TARGET_FILE:drivelink-vdev>)
set_tests_properties(host-cli-golden PROPERTIES TIMEOUT 90)
add_test(NAME host-aux-bus-bench-script COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_aux_bus_bench.py)
set_tests_properties(host-aux-bus-bench-script PROPERTIES TIMEOUT 30)
add_test(NAME host-aux-hil-bench-script COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_aux_hil_bench.py)
set_tests_properties(host-aux-hil-bench-script PROPERTIES TIMEOUT 30)
add_test(NAME host-cli-replay COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cli_replay.py --cli $<TARGET_FILE:drivelink-cli>)
set_tests_properties(host-cli-replay PROPERTIES TIMEOUT 90)

add_executable(model_probe model_probe.cpp)
target_link_libraries(model_probe PRIVATE drivelink)
add_test(NAME host-model COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/model_integration.py --probe $<TARGET_FILE:model_probe> --cli $<TARGET_FILE:drivelink-cli> --vdev $<TARGET_FILE:drivelink-vdev>)
set_tests_properties(host-model PROPERTIES TIMEOUT 120)
add_executable(config_apply_probe config_apply_probe.cpp)
target_link_libraries(config_apply_probe PRIVATE drivelink)
add_test(NAME host-config-apply COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/config_apply_integration.py
  --probe $<TARGET_FILE:config_apply_probe> --cli $<TARGET_FILE:drivelink-cli> --vdev $<TARGET_FILE:drivelink-vdev>)
set_tests_properties(host-config-apply PROPERTIES TIMEOUT 120)
add_test(NAME host-config-cli COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/config_cli_integration.py
  --cli $<TARGET_FILE:drivelink-cli> --vdev $<TARGET_FILE:drivelink-vdev>)
set_tests_properties(host-config-cli PROPERTIES TIMEOUT 120)
add_executable(link_probe link_probe.cpp)
target_link_libraries(link_probe PRIVATE drivelink)
add_test(NAME host-link COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/link_integration.py --probe $<TARGET_FILE:link_probe> --cli $<TARGET_FILE:drivelink-cli> --vdev $<TARGET_FILE:drivelink-vdev>)
set_tests_properties(host-link PROPERTIES TIMEOUT 300)
add_executable(async_probe async_probe.cpp)
target_link_libraries(async_probe PRIVATE drivelink)
add_test(NAME host-async COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/async_integration.py --probe $<TARGET_FILE:async_probe> --vdev $<TARGET_FILE:drivelink-vdev>)
set_tests_properties(host-async PROPERTIES TIMEOUT 45)
add_test(NAME host-hil-vdev
  COMMAND ${Python3_EXECUTABLE} -m pytest
    -c ${CMAKE_CURRENT_SOURCE_DIR}/hil/pytest.ini
    ${CMAKE_CURRENT_SOURCE_DIR}/hil
    --ignore=${CMAKE_CURRENT_SOURCE_DIR}/hil/tests
    --target vdev
    --cli $<TARGET_FILE:drivelink-cli>
    --vdev $<TARGET_FILE:drivelink-vdev>
    --probe-async $<TARGET_FILE:async_probe>
    --probe-link $<TARGET_FILE:link_probe>)
set_tests_properties(host-hil-vdev PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} TIMEOUT 300)
add_executable(host_concurrency_tests test_async.cpp)
target_compile_definitions(host_concurrency_tests PRIVATE DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN)
target_include_directories(host_concurrency_tests SYSTEM PRIVATE ../../firmware/test/native/third_party/doctest)
target_link_libraries(host_concurrency_tests PRIVATE drivelink drivelink_asio)
add_test(NAME host-concurrency COMMAND host_concurrency_tests)
set_tests_properties(host-concurrency PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
option(DRIVELINK_TSAN "Instrument the host library and concurrency tests with ThreadSanitizer" OFF)
if(DRIVELINK_TSAN)
  if(WIN32 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    message(FATAL_ERROR "DRIVELINK_TSAN requires GNU on Linux")
  endif()
  target_compile_options(drivelink PUBLIC -fsanitize=thread -fno-omit-frame-pointer -Wno-tsan)
  target_link_options(drivelink PUBLIC -fsanitize=thread)
endif()
