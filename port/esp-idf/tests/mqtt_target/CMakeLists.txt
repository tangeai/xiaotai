# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.22)
get_filename_component(repo "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
include("${repo}/firmware/esp-idf/xiaotai_components.cmake")
xiaotai_components(xiaotai_port)
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS})
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mqtt_target)
