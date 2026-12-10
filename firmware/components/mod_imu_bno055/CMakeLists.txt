idf_component_register(
    SRCS "src/state.cpp" "src/driver.cpp" "src/module.cpp"
    INCLUDE_DIRS "include"
    REQUIRES core core_os protocol
    PRIV_REQUIRES mod_bus)
