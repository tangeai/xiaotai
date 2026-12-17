# ESP32-S31 Mosaico, 3.0 basic build (board boards/espressif/esp-mosaico-v3,
# product products/mosaico-s31-basic). Only ESP-IDF 6.1 knows the esp32s31
# target. The 3.0 layers join as ESP-IDF components through
# ../../xiaotai_components.cmake; the board package is boards/espressif/esp-mosaico-v3.
# No TiRTC: ESP32-S31 has no package on the TiRTC release site yet (net/rtc/sources.json).
cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/../../xiaotai_components.cmake")
# The component list and the board directory come from the manifests through
# tools/generate_3_0_config.py; generated/ is committed and checked in CI. The
# list is what the board can use; ESP-IDF compiles only what main requires.
include("${CMAKE_CURRENT_LIST_DIR}/generated/xiaotai_3_0.cmake")
xiaotai_components(${XIAOTAI_COMPONENTS})
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS} "${XIAOTAI_REPO}/${XIAOTAI_BOARD_DIR}")
# Build main and what it requires, nothing else of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mosaico_s31_xiaotai)
