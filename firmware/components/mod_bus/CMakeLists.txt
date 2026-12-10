# Native tests and vdev build bus.sim from their own CMake lists.
idf_component_register(SRCS "src/bus_spi.cpp" "src/bus_i2c.cpp"
                       INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "priv_include"
                       REQUIRES core protocol
                       PRIV_REQUIRES core_os bus_master_idf)
