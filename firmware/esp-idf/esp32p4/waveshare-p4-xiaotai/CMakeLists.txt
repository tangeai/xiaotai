# Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 (chip revision 3.x), 3.0 basic build
# (board boards/waveshare/p4-rev3-v3, product products/waveshare-p4-basic).
# The 3.0 layers join as ESP-IDF components through ../../xiaotai_components.cmake;
# the board package is boards/waveshare/p4-rev3-v3. The same port, framework,
# hal, core/desk and app/desk_console sources as the Windows sample and the
# ESP32-S31 build. No TiRTC in this basic build.
cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/../../xiaotai_components.cmake")
# The component list and the board directory come from the manifests through
# tools/generate_3_0_config.py; generated/ is committed and checked in CI.
include("${CMAKE_CURRENT_LIST_DIR}/generated/xiaotai_3_0.cmake")
xiaotai_components(${XIAOTAI_COMPONENTS})
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS} "${XIAOTAI_REPO}/${XIAOTAI_BOARD_DIR}")
# Build main and what it requires, nothing else of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(waveshare_p4_xiaotai)
