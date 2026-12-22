# ESP32-S31 Mosaico, 3.0 basic build (board boards/espressif/esp-mosaico-v3,
# product products/companion). Only ESP-IDF 6.1 knows the esp32s31
# target. The 3.0 layers join as ESP-IDF components through
# ../../xiaotai_components.cmake; the board package is boards/espressif/esp-mosaico-v3.
# No TiRTC by default; the optional TiRTC build takes the official files of
# one net/rtc/sources.json entry (the official component repository's
# ESP-IDF 6.1 archive for esp32s31):
#   python3 tools/tirtc_sources.py fetch esp32s31-idf6.1
#   idf.py -DXIAOTAI_TIRTC_DIR=<repo>/tirtc-sdk/esp32s31-idf6.1 build
cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/../../xiaotai_components.cmake")
# The component list and the board directory come from the manifests through
# tools/generate_3_0_config.py; generated/ is committed and checked in CI. The
# list is what the board can use; ESP-IDF compiles only what main requires.
include("${CMAKE_CURRENT_LIST_DIR}/generated/xiaotai_3_0.cmake")
if(XIAOTAI_APP_USB_CDC)
    set(XIAOTAI_PORT_USB_CDC ON)
endif()
# The firmware version is the repository's VERSION, carried by the generated
# file: the app descriptor, xiaotai_firmware() and the device profile show it.
set(PROJECT_VER "${XIAOTAI_FIRMWARE_VERSION}")
set(XIAOTAI_TIRTC_DIR "" CACHE PATH "Folder with the official TiRTC files (empty: no TiRTC)")
set(XIAOTAI_TIRTC_PACKAGE "esp32s31-idf6.1" CACHE STRING "net/rtc/sources.json entry of those files")
set(xiaotai_build_components ${XIAOTAI_COMPONENTS})
if(XIAOTAI_TIRTC_DIR)
    list(APPEND xiaotai_build_components xiaotai_rtc_tirtc)
    # ESP-IDF reads main's requirements in a child CMake run that sees the
    # environment, not this cache.
    set(ENV{XIAOTAI_TIRTC_DIR} "${XIAOTAI_TIRTC_DIR}")
    # The settings the archive was built with (picolibc, 1000 Hz tick).
    set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults;${CMAKE_CURRENT_LIST_DIR}/sdkconfig.tirtc")
endif()
xiaotai_components(${xiaotai_build_components})
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS} "${XIAOTAI_REPO}/${XIAOTAI_BOARD_DIR}")
# Build main and what it requires, nothing else of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mosaico_s31_xiaotai)
