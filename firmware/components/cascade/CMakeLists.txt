# Pure C++20: no IDF dependency. Shared with the aux controller targets.
idf_component_register(SRCS "src/cascade.cpp" INCLUDE_DIRS "include" REQUIRES pid)
