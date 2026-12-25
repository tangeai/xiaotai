# Xmini-C3 V3 board, 3.0 basic build (board boards/xmini/c3-v3, product
# products/companion), ESP-IDF 6.1: the first T1 build, ESP32-C3 without
# PSRAM. The 3.0 layers join as ESP-IDF components through
# ../../xiaotai_components.cmake; the board package is boards/xmini/c3-v3.
# No TiRTC by default; the optional TiRTC build takes the official files of one
# net/rtc/sources.json entry:
#   python3 tools/tirtc_sources.py fetch esp32c3-idf6.1
#   idf.py -DXIAOTAI_TIRTC_DIR=<repo>/tirtc-sdk/esp32c3-idf6.1 build
cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/../../xiaotai_components.cmake")
# The component list and the board directory come from the manifests through
# tools/generate_3_0_config.py; generated/ is committed and checked in CI. The
# list is what the board can use; ESP-IDF compiles only what main requires.
include("${CMAKE_CURRENT_LIST_DIR}/generated/xiaotai_3_0.cmake")
# The firmware version is the repository's VERSION, carried by the generated
# file: the app descriptor, xiaotai_firmware() and the device profile show it.
set(PROJECT_VER "${XIAOTAI_FIRMWARE_VERSION}")
set(XIAOTAI_TIRTC_DIR "" CACHE PATH "Folder with the official TiRTC files (empty: no TiRTC)")
if(NOT XIAOTAI_TIRTC_DIR AND NOT "$ENV{XIAOTAI_TIRTC_DIR}" STREQUAL "")
    set(XIAOTAI_TIRTC_DIR "$ENV{XIAOTAI_TIRTC_DIR}" CACHE PATH "Folder with the official TiRTC files (empty: no TiRTC)" FORCE)
endif()
set(XIAOTAI_TIRTC_PACKAGE "esp32c3-idf6.1" CACHE STRING "net/rtc/sources.json entry of those files")
set(components ${XIAOTAI_COMPONENTS})
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
if(XIAOTAI_TIRTC_DIR)
    list(APPEND components xiaotai_rtc_tirtc)
    # ESP-IDF reads main's requirements in a child CMake run that sees the
    # environment, not this cache.
    set(ENV{XIAOTAI_TIRTC_DIR} "${XIAOTAI_TIRTC_DIR}")
    # The settings the archive was built with (picolibc, 1000 Hz tick).
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.tirtc")
endif()
xiaotai_components(${components})
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS} "${XIAOTAI_REPO}/${XIAOTAI_BOARD_DIR}")
# T1 (4 MB flash, a 128x64 OLED without the touch UI): leave the status
# panel's 16x16 Chinese glyphs (about 230 KB) out of the build.
set(XIAOTAI_STATUS_PANEL_CJK OFF)
# Build main and what it requires, nothing else of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(xmini_c3_xiaotai)
