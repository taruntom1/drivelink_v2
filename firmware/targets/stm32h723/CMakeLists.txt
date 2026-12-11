cmake_minimum_required(VERSION 3.20)

get_filename_component(DRIVELINK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${DRIVELINK_ROOT}/cmake/DriveLinkVersion.cmake)

project(drivelink_stm32h723
    VERSION ${DRIVELINK_VERSION}
    DESCRIPTION "DriveLink bare-metal firmware for STM32H723"
    LANGUAGES C CXX ASM
)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    add_compile_options(-Os -g3)
endif()

# Enforce single Cortex-M7 hard-float ABI across all vendored and first-party targets.
add_compile_options(-mcpu=cortex-m7 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb)
add_link_options(-mcpu=cortex-m7 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb)

# Parse single-source flash & RAM layout (D-85).
set(_mm_json_path "${CMAKE_CURRENT_SOURCE_DIR}/memory_map.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_mm_json_path}")
file(READ "${_mm_json_path}" _mm_json)

string(JSON MM_FLASH_SECTOR_BYTES  GET "${_mm_json}" "flash_sector_bytes")
string(JSON MM_FLASH_LOADER_ORIGIN GET "${_mm_json}" "flash" "loader" "origin")
string(JSON MM_FLASH_LOADER_SIZE   GET "${_mm_json}" "flash" "loader" "size_bytes")
string(JSON MM_FLASH_APP_ORIGIN    GET "${_mm_json}" "flash" "app" "origin")
string(JSON MM_FLASH_APP_SIZE      GET "${_mm_json}" "flash" "app" "size_bytes")

string(JSON MM_RAM_ITCM_ORIGIN       GET "${_mm_json}" "ram" "itcm" "origin")
string(JSON MM_RAM_ITCM_SIZE         GET "${_mm_json}" "ram" "itcm" "size_bytes")
string(JSON MM_RAM_DTCM_ORIGIN       GET "${_mm_json}" "ram" "dtcm" "origin")
string(JSON MM_RAM_DTCM_SIZE         GET "${_mm_json}" "ram" "dtcm" "size_bytes")
string(JSON MM_RAM_AXISRAM_ORIGIN    GET "${_mm_json}" "ram" "axisram" "origin")
string(JSON MM_RAM_AXISRAM_SIZE      GET "${_mm_json}" "ram" "axisram" "size_bytes")
string(JSON MM_RAM_D2_DMA_ORIGIN     GET "${_mm_json}" "ram" "d2_dma" "origin")
string(JSON MM_RAM_D2_DMA_SIZE       GET "${_mm_json}" "ram" "d2_dma" "size_bytes")
string(JSON MM_RAM_SRAM4_RET_ORIGIN  GET "${_mm_json}" "ram" "sram4_ret" "origin")
string(JSON MM_RAM_SRAM4_RET_SIZE    GET "${_mm_json}" "ram" "sram4_ret" "size_bytes")
string(JSON MM_RAM_SRAM4_BDMA_ORIGIN GET "${_mm_json}" "ram" "sram4_bdma" "origin")
string(JSON MM_RAM_SRAM4_BDMA_SIZE   GET "${_mm_json}" "ram" "sram4_bdma" "size_bytes")

string(JSON MM_LOADER_STACK_BYTES GET "${_mm_json}" "main_stack" "loader_bytes")
string(JSON MM_APP_STACK_BYTES    GET "${_mm_json}" "main_stack" "app_bytes")
string(JSON MM_HANDOFF_OFFSET     GET "${_mm_json}" "handoff_offset")
string(JSON MM_ECC_FLUSH_OFFSET   GET "${_mm_json}" "ecc_flush_offset")

# Validate memory_map.json layout invariants at configure time (D-85).
if(NOT MM_FLASH_SECTOR_BYTES EQUAL 131072)
    message(FATAL_ERROR "Expected STM32H723 128 KB flash_sector_bytes, got ${MM_FLASH_SECTOR_BYTES}")
endif()
math(EXPR _loader_end "${MM_FLASH_LOADER_ORIGIN} + ${MM_FLASH_LOADER_SIZE}")
math(EXPR _app_origin_dec "${MM_FLASH_APP_ORIGIN} + 0")
math(EXPR _loader_origin_mod "${MM_FLASH_LOADER_ORIGIN} % ${MM_FLASH_SECTOR_BYTES}")
math(EXPR _loader_size_mod "${MM_FLASH_LOADER_SIZE} % ${MM_FLASH_SECTOR_BYTES}")
math(EXPR _app_size_mod "${MM_FLASH_APP_SIZE} % ${MM_FLASH_SECTOR_BYTES}")
math(EXPR _total_flash "${MM_FLASH_LOADER_SIZE} + ${MM_FLASH_APP_SIZE}")
if(NOT _loader_origin_mod EQUAL 0 OR NOT _loader_size_mod EQUAL 0 OR NOT _app_size_mod EQUAL 0)
    message(FATAL_ERROR "Flash regions must align to ${MM_FLASH_SECTOR_BYTES}-byte sectors")
endif()
if(MM_FLASH_LOADER_SIZE LESS_EQUAL 0 OR MM_FLASH_APP_SIZE LESS_EQUAL 0)
    message(FATAL_ERROR "Flash slots must have positive size")
endif()
if(NOT _loader_end EQUAL _app_origin_dec)
    message(FATAL_ERROR "FLASH_APP (${MM_FLASH_APP_ORIGIN}) must follow FLASH_LOADER end (${_loader_end})")
endif()
if(_total_flash GREATER 1048576)
    message(FATAL_ERROR "Combined flash slots (${_total_flash}) exceed 1 MB STM32H723VG flash")
endif()

math(EXPR _sram4_ret_end "${MM_RAM_SRAM4_RET_ORIGIN} + ${MM_RAM_SRAM4_RET_SIZE}")
math(EXPR _sram4_bdma_origin_dec "${MM_RAM_SRAM4_BDMA_ORIGIN} + 0")
math(EXPR _sram4_total "${MM_RAM_SRAM4_RET_SIZE} + ${MM_RAM_SRAM4_BDMA_SIZE}")
if(NOT _sram4_ret_end EQUAL _sram4_bdma_origin_dec OR NOT _sram4_total EQUAL 16384)
    message(FATAL_ERROR "SRAM4 regions must be contiguous and sum to 16384 bytes")
endif()

math(EXPR _handoff_mod "${MM_HANDOFF_OFFSET} % 4")
math(EXPR _flush_mod "${MM_ECC_FLUSH_OFFSET} % 4")
math(EXPR _handoff_end "${MM_HANDOFF_OFFSET} + 256")
math(EXPR _flush_end "${MM_ECC_FLUSH_OFFSET} + 4")
if(NOT _handoff_mod EQUAL 0 OR NOT _flush_mod EQUAL 0 OR
   _handoff_end GREATER MM_ECC_FLUSH_OFFSET OR _flush_end GREATER MM_RAM_SRAM4_RET_SIZE)
    message(FATAL_ERROR "Invalid handoff_offset / ecc_flush_offset within SRAM4_RET")
endif()
math(EXPR MM_SRAM4_HANDOFF_RESERVED_BYTES "((${MM_ECC_FLUSH_OFFSET} + 4 + 7) / 8) * 8")

math(EXPR _loader_stack_mod "${MM_LOADER_STACK_BYTES} % 8")
math(EXPR _app_stack_mod "${MM_APP_STACK_BYTES} % 8")
if(NOT _loader_stack_mod EQUAL 0 OR NOT _app_stack_mod EQUAL 0 OR
   NOT MM_LOADER_STACK_BYTES LESS MM_RAM_DTCM_SIZE OR NOT MM_APP_STACK_BYTES LESS MM_RAM_DTCM_SIZE)
    message(FATAL_ERROR "Main stack sizes must be 8-byte aligned and smaller than DTCM")
endif()

math(EXPR MM_APP_VECT_TAB_OFFSET "${MM_FLASH_APP_ORIGIN} - ${MM_FLASH_LOADER_ORIGIN}" OUTPUT_FORMAT HEXADECIMAL)

set(_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(_gen_ld "${_gen_dir}/stm32h723_memory.ld")
set(_gen_hpp "${_gen_dir}/include/target/memory_map.hpp")

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/linker/stm32h723_memory.ld.in"
    "${_gen_ld}"
    @ONLY
)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/config/memory_map.hpp.in"
    "${_gen_hpp}"
    @ONLY
)

add_library(drivelink_stm32_cmsis INTERFACE)
target_include_directories(drivelink_stm32_cmsis SYSTEM INTERFACE
    "${DRIVELINK_ROOT}/vendor/cmsis_core/Include"
    "${DRIVELINK_ROOT}/vendor/cmsis_device_h7/Include"
    "${DRIVELINK_ROOT}/vendor/stm32h7xx_hal_driver/Inc"
)
target_include_directories(drivelink_stm32_cmsis INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/config"
    "${_gen_dir}/include"
)
target_compile_definitions(drivelink_stm32_cmsis INTERFACE
    STM32H723xx
    USE_FULL_LL_DRIVER
    HSE_VALUE=25000000U
)

add_subdirectory("${DRIVELINK_ROOT}/hwcaps" "${CMAKE_CURRENT_BINARY_DIR}/hwcaps" EXCLUDE_FROM_ALL)
set_target_properties(drivelink_hwcaps PROPERTIES POSITION_INDEPENDENT_CODE OFF)

add_subdirectory("${DRIVELINK_ROOT}/firmware/platforms/stm32/boot" "${CMAKE_CURRENT_BINARY_DIR}/stm32_boot")
add_subdirectory("${DRIVELINK_ROOT}/firmware/platforms/stm32/cortex_m7" "${CMAKE_CURRENT_BINARY_DIR}/stm32_cm7")

# Vendored ST LL source (no -Werror; headers included as SYSTEM).
add_library(stm32h723_ll STATIC
    "${DRIVELINK_ROOT}/vendor/stm32h7xx_hal_driver/Src/stm32h7xx_ll_rcc.c"
)
target_link_libraries(stm32h723_ll PUBLIC drivelink_stm32_cmsis)

# Vendored CMSIS system_stm32h7xx.c for loader (provides SystemCoreClock / SystemCoreClockUpdate; loader never calls SystemInit or writes PWR_CR3).
add_library(stm32h723_sys_loader STATIC
    "${DRIVELINK_ROOT}/vendor/cmsis_device_h7/Source/Templates/system_stm32h7xx.c"
)
target_link_libraries(stm32h723_sys_loader PUBLIC drivelink_stm32_cmsis)

# Vendored CMSIS system_stm32h7xx.c for app (D2 SRAM clocks enabled, VTOR offset 0x20000, no PWR_CR3 write).
add_library(stm32h723_sys_app STATIC
    "${DRIVELINK_ROOT}/vendor/cmsis_device_h7/Source/Templates/system_stm32h7xx.c"
)
target_compile_definitions(stm32h723_sys_app PRIVATE
    DATA_IN_D2_SRAM
    USER_VECT_TAB_ADDRESS
    "VECT_TAB_OFFSET=${MM_APP_VECT_TAB_OFFSET}U"
)
target_link_libraries(stm32h723_sys_app PUBLIC drivelink_stm32_cmsis)

# Vendored FreeRTOS-Kernel (ARM_CM4F port for Cortex-M7 r1p2, heap_4 in AXI SRAM).
add_library(stm32h723_freertos STATIC
    "${DRIVELINK_ROOT}/vendor/freertos_kernel/list.c"
    "${DRIVELINK_ROOT}/vendor/freertos_kernel/queue.c"
    "${DRIVELINK_ROOT}/vendor/freertos_kernel/tasks.c"
    "${DRIVELINK_ROOT}/vendor/freertos_kernel/portable/GCC/ARM_CM4F/port.c"
    "${DRIVELINK_ROOT}/vendor/freertos_kernel/portable/MemMang/heap_4.c"
)
target_include_directories(stm32h723_freertos SYSTEM PUBLIC
    "${DRIVELINK_ROOT}/vendor/freertos_kernel/include"
    "${DRIVELINK_ROOT}/vendor/freertos_kernel/portable/GCC/ARM_CM4F"
)
target_link_libraries(stm32h723_freertos PUBLIC drivelink_stm32_cmsis)

function(drivelink_h723_finalize_elf target_name linker_script)
    set_target_properties(${target_name} PROPERTIES
        OUTPUT_NAME "${target_name}"
        SUFFIX ".elf"
        CXX_EXTENSIONS OFF
        LINK_DEPENDS "${linker_script};${_gen_ld}"
    )
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    target_compile_options(${target_name} PRIVATE
        $<$<OR:$<COMPILE_LANGUAGE:C>,$<COMPILE_LANGUAGE:CXX>>:-Wall;-Wextra;-Werror>
    )
    target_link_options(${target_name} PRIVATE
        "-L${_gen_dir}"
        "-T${linker_script}"
        "-Wl,-Map=$<TARGET_FILE_DIR:${target_name}>/${target_name}.map"
        "-Wl,--no-warn-rwx-segments"
    )
    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND "${CMAKE_OBJCOPY}" -O binary "$<TARGET_FILE:${target_name}>" "$<TARGET_FILE_DIR:${target_name}>/${target_name}.bin"
        COMMAND "${CMAKE_OBJCOPY}" -O ihex "$<TARGET_FILE:${target_name}>" "$<TARGET_FILE_DIR:${target_name}>/${target_name}.hex"
        COMMAND "${CMAKE_SIZE}" "$<TARGET_FILE:${target_name}>"
        COMMENT "Generating .bin/.hex and reporting size for ${target_name}"
    )
endfunction()

# Sector-0 minimal loader
add_executable(drivelink_h723_loader
    bootloader/loader_startup.s
    bootloader/main.cpp
    src/board_io.cpp
    src/syscalls.cpp
)
target_include_directories(drivelink_h723_loader PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(drivelink_h723_loader PRIVATE
    drivelink_stm32_cm7
    drivelink_stm32_boot
    drivelink_stm32_cmsis
    drivelink::hwcaps
    stm32h723_sys_loader
)
drivelink_h723_finalize_elf(drivelink_h723_loader "${CMAKE_CURRENT_SOURCE_DIR}/linker/loader.ld")

# Minimal FreeRTOS + IWDG application (Sectors 1..7)
add_executable(drivelink_h723_app
    app/app_startup.s
    app/main.cpp
    src/startup_init.cpp
    src/mpu_config.cpp
    src/clocks.cpp
    src/board_io.cpp
    src/syscalls.cpp
)
target_include_directories(drivelink_h723_app PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(drivelink_h723_app PRIVATE
    drivelink_stm32_cm7
    drivelink_stm32_boot
    drivelink_stm32_cmsis
    drivelink::hwcaps
    stm32h723_sys_app
    stm32h723_ll
    stm32h723_freertos
)
drivelink_h723_finalize_elf(drivelink_h723_app "${CMAKE_CURRENT_SOURCE_DIR}/linker/app.ld")
