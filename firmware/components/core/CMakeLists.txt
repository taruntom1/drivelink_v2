# Platform-independent registry, loop, command and persistence code.
set(core_sources
    "src/capture_service.cpp"
    "src/ota_service.cpp"
    "src/testgen_service.cpp"
    "src/command_service.cpp"
    "src/group_service.cpp"
    "src/source_service.cpp"
    "src/config_blob.cpp"
    "src/core.cpp"
    "src/safety.cpp"
    "src/crc32.cpp"
    "src/instance.cpp"
    "src/layout_validation.cpp"
    "src/loop.cpp"
    "src/loop_instance.cpp"
    "src/param_service.cpp"
    "src/pending_layout.cpp"
    "src/boot.cpp"
    "src/link_service.cpp"
    "src/link_settings.cpp"
    "src/persistence.cpp"
    "src/ram_estimate.cpp"
    "src/registry.cpp"
    "src/value.cpp"
    "src/wiring_order.cpp"
)

if(ESP_PLATFORM)
    set(idf_backend "../../platforms/esp_idf/core/src")
    idf_component_register(
        SRCS ${core_sources} "${idf_backend}/core_config_idf.cpp" "${idf_backend}/core_link.cpp"
        INCLUDE_DIRS "include"
        REQUIRES core_os protocol hwcaps
        PRIV_REQUIRES link diag)
else()
    add_library(drivelink_core STATIC ${core_sources})
    target_include_directories(drivelink_core PUBLIC "include")
    target_link_libraries(drivelink_core PUBLIC drivelink_core_os drivelink::protocol drivelink::hwcaps)
    target_compile_features(drivelink_core PUBLIC cxx_std_23)
endif()
