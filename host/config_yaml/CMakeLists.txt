add_library(drivelink_config_yaml STATIC src/parse.cpp src/emit.cpp src/schema.cpp src/rapidyaml.cpp)
target_include_directories(drivelink_config_yaml PUBLIC include)
target_include_directories(drivelink_config_yaml SYSTEM PRIVATE ${rapidyaml_SOURCE_DIR})
target_link_libraries(drivelink_config_yaml PUBLIC drivelink::drivelink)
