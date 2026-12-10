# Pure C++20: no IDF dependency. Shared with the aux controller targets.
idf_component_register(SRCS "src/velocity_estimator.cpp" INCLUDE_DIRS "include")
