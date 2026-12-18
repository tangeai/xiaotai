# Xmini-C3 V3 board, 3.0 basic build (board boards/xmini/c3-v3-v3, product
# products/xmini-c3-basic), ESP-IDF 6.1: the first T1 build, ESP32-C3 without
# PSRAM. The 3.0 layers join as ESP-IDF components through
# ../../xiaotai_components.cmake; the board package is boards/xmini/c3-v3-v3.
# No TiRTC: the T1 build has no optional TiRTC variant yet.
cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/../../xiaotai_components.cmake")
# The component list and the board directory come from the manifests through
# tools/generate_3_0_config.py; generated/ is committed and checked in CI. The
# list is what the board can use; ESP-IDF compiles only what main requires.
include("${CMAKE_CURRENT_LIST_DIR}/generated/xiaotai_3_0.cmake")
# The firmware version is the repository's VERSION, carried by the generated
# file: the app descriptor, xiaotai_firmware() and the device profile show it.
set(PROJECT_VER "${XIAOTAI_FIRMWARE_VERSION}")
xiaotai_components(${XIAOTAI_COMPONENTS})
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS} "${XIAOTAI_REPO}/${XIAOTAI_BOARD_DIR}")
# T1 (4 MB flash, a 128x64 OLED without the touch UI): leave the status
# panel's 16x16 Chinese glyphs (about 230 KB) out of the build.
set(XIAOTAI_STATUS_PANEL_CJK OFF)
# Build main and what it requires, nothing else of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(xmini_c3_xiaotai)
