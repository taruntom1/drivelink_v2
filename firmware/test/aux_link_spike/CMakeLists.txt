cmake_minimum_required(VERSION 3.16)

# Aux link transport spike (plans/aux_controller/, Phase 2): a reference app,
# built by hand (README.md), not by a validate check.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components/rtos_util"
                         "${CMAKE_CURRENT_LIST_DIR}/../../../protocol")
# Build only main and what it REQUIRES.
set(COMPONENTS main)

include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/DriveLinkVersion.cmake)
if(NOT DEFINED PROJECT_VER)
    set(PROJECT_VER "${DRIVELINK_VERSION_FULL}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(aux_link_spike)
