set(COMPONENTS ${CMAKE_CURRENT_LIST_DIR}/../../firmware/components)
set(CORE_SOURCES
  boot link_service link_settings ota_service
  testgen_service capture_service config_blob command_service group_service source_service core safety crc32 instance layout_validation loop loop_instance
  param_service pending_layout persistence ram_estimate registry value wiring_order)
set(SOURCES)
foreach(source IN LISTS CORE_SOURCES)
  list(APPEND SOURCES ${COMPONENTS}/core/src/${source}.cpp)
endforeach()
add_library(drivelink_native_core STATIC ${SOURCES}
  ${COMPONENTS}/core_os/backend/native/src/ota_native.cpp
  ${COMPONENTS}/mod_mock/src/modules.cpp
  ${COMPONENTS}/mod_imu_bno055/src/state.cpp
  ${COMPONENTS}/mod_motor/src/controller.cpp
  ${COMPONENTS}/core_os/backend/native/src/realtime_native.cpp
    ${COMPONENTS}/core_os/backend/native/src/core_os_native.cpp
  ${COMPONENTS}/core_os/backend/native/src/periodic_timer_native.cpp
  ${COMPONENTS}/core_os/backend/native/src/kv_store_native.cpp
  ${COMPONENTS}/core_os/backend/native/src/native_file.cpp
  ${COMPONENTS}/diag/src/diag_protocol.cpp
  ${COMPONENTS}/diag/src/diag_table.cpp)
target_include_directories(drivelink_native_core PUBLIC
  ${COMPONENTS}/core/include ${COMPONENTS}/mod_mock/include
  ${COMPONENTS}/mod_motor/include ${COMPONENTS}/pid/include
  ${COMPONENTS}/velocity_estimator/include ${COMPONENTS}/cascade/include
  ${COMPONENTS}/mod_imu_bno055/include
  ${COMPONENTS}/core_os/include ${COMPONENTS}/core_os/backend/native/include
  ${COMPONENTS}/diag/include ${COMPONENTS}/diag/priv_include)
target_link_libraries(drivelink_native_core PUBLIC drivelink::protocol Threads::Threads)
target_compile_features(drivelink_native_core PUBLIC cxx_std_23)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  # Match firmware/test/native's warning policy for the shared firmware code.
  target_compile_options(drivelink_native_core PUBLIC -Wno-unused-parameter -Wno-sign-compare)
endif()
# The aux controller's common code: bus.sim hosts it for each simulated aux.
if(NOT TARGET drivelink_aux_common)
  add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../aux_controller/common aux_common)
endif()
target_link_libraries(drivelink_native_core PUBLIC drivelink_motor_control)
add_executable(drivelink-vdev
  src/main.cpp
  src/servo_hw_sim.cpp
  src/motor_hw_sim.cpp
  src/aux_plant.cpp
  ${COMPONENTS}/mod_servo/src/servo_pwm.cpp
  # The aux raw-I/O types: the shared motor and servo logic, the link.aux
  # node and its aux backends, and bus.sim.
  ${COMPONENTS}/mod_motor/src/pwm_dir.cpp
  ${COMPONENTS}/mod_motor/src/quadrature.cpp
  ${COMPONENTS}/mod_aux_link/src/engine.cpp
  ${COMPONENTS}/mod_aux_link/src/module.cpp
  ${COMPONENTS}/mod_aux_link/src/backends.cpp
  ${COMPONENTS}/mod_aux_link/src/aux_types.cpp
  ${COMPONENTS}/mod_aux_link/src/aux_controller.cpp
  ${COMPONENTS}/mod_aux_link/src/native/reset_line_native.cpp
  ${COMPONENTS}/mod_bus/src/sim/bus_sim.cpp)
target_include_directories(drivelink-vdev PRIVATE src ${COMPONENTS}/mod_servo/include
  ${COMPONENTS}/mod_aux_link/include ${COMPONENTS}/mod_aux_link/src/native
  ${COMPONENTS}/mod_bus/include ${COMPONENTS}/mod_bus/src/sim)
target_link_options(drivelink_native_core INTERFACE -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc)
target_link_libraries(drivelink-vdev PRIVATE drivelink_native_core drivelink_aux_common drivelink_asio drivelink)
if(WIN32)
  target_link_libraries(drivelink-vdev PRIVATE winmm)
endif()
set(DRIVELINK_VDEV_BUILD_ID "" CACHE STRING "Override vdev's 16-hex source build id")
set(BUILD_ID ${DRIVELINK_VDEV_BUILD_ID})
if(NOT BUILD_ID)
  execute_process(COMMAND git rev-parse --short=16 HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} OUTPUT_VARIABLE BUILD_ID OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
string(LENGTH "${BUILD_ID}" BUILD_ID_LENGTH)
if(NOT BUILD_ID MATCHES "^[0-9a-fA-F]+$" OR NOT BUILD_ID_LENGTH EQUAL 16)
  # Source archives and Windows worktree gitfiles viewed from WSL have no
  # usable Git metadata. Keep the wire identity defined in either case.
  set(BUILD_ID "0000000000000000")
endif()
set(DRIVELINK_VDEV_RESOLVED_BUILD_ID "${BUILD_ID}" PARENT_SCOPE)
# vdev reports <VERSION>-vdev: deterministic, and the -vdev marker makes physical preflights refuse it.
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/vdev_build_info.cpp
  CONTENT "#include \"build_info.hpp\"\nnamespace drivelink::vdev {\nconst char *buildId() noexcept { return \"@BUILD_ID@\"; }\nconst char *version() noexcept { return \"@DRIVELINK_VERSION@-vdev\"; }\n}\n"
  @ONLY)
target_sources(drivelink-vdev PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated/vdev_build_info.cpp)
