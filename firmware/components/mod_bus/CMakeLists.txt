# mod_bus: the bus API (include/mod_bus/bus.hpp) and the bus types. On the
# device the component is the API alone for now; bus.spi and bus.i2c come in
# src/idf/ (aux controller Phase 5c). bus.sim (src/sim/) is native-only: the
# native tests and vdev build it from their own CMake lists.
idf_component_register(INCLUDE_DIRS "include" REQUIRES protocol)
