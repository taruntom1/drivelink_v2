# The native tests and virtual device link the same shared firmware components.
# Each caller selects its own hardware fakes and registers its own module types.
# Core checks pins against the hwcaps board tables; a caller may add hwcaps first.
if(NOT TARGET drivelink_hwcaps)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../hwcaps" "${CMAKE_CURRENT_BINARY_DIR}/hwcaps")
endif()
foreach(component IN ITEMS diag core_os core bus_master mod_bus mod_motor mod_servo mod_imu_bno055 mod_aux_link mod_mock)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/${component}"
                     "${CMAKE_CURRENT_BINARY_DIR}/firmware/${component}")
endforeach()

set(DRIVELINK_NATIVE_FIRMWARE_TARGETS
    drivelink_core_os drivelink_core drivelink_diag drivelink_mod_bus
    drivelink_mod_motor drivelink_mod_servo drivelink_mod_imu_bno055
    drivelink_mod_aux_link drivelink_mod_mock drivelink_bus_sim)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(library IN LISTS DRIVELINK_NATIVE_FIRMWARE_TARGETS)
        target_compile_options(${library} PRIVATE -Wno-unused-parameter -Wno-sign-compare)
    endforeach()
endif()
