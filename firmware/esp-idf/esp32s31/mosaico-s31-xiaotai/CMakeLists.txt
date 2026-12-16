# ESP32-S31 Mosaico, 3.0 basic build (board boards/espressif/esp-mosaico-v3,
# product products/mosaico-s31-basic). Only ESP-IDF 6.1 knows the esp32s31
# target. The 3.0 layers join as ESP-IDF components through
# ../../xiaotai_components.cmake; the board package is boards/espressif/esp-mosaico-v3.
# No TiRTC: ESP32-S31 has no package on the TiRTC release site yet (net/rtc/sources.json).
cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/../../xiaotai_components.cmake")
xiaotai_components(xiaotai_port xiaotai_framework xiaotai_hal xiaotai_desk xiaotai_desk_console)
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS} "${XIAOTAI_REPO}/boards/espressif/esp-mosaico-v3")
# Build main and what it requires, nothing else of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mosaico_s31_xiaotai)
