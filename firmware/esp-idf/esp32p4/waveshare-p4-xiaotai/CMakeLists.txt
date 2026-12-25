# Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 (chip revision 3.x), 3.0 basic build
# (board boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5, product products/companion).
# The 3.0 layers join as ESP-IDF components through ../../xiaotai_components.cmake;
# the board package is boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5. The same port, framework,
# hal, core/desk and app/desk_console sources as the Windows sample and the
# ESP32-S31 build. No TiRTC by default; the optional TiRTC build takes the
# official files of one net/rtc/sources.json entry:
#   python3 tools/tirtc_sources.py fetch esp32p4-idf6.1
#   idf.py -DXIAOTAI_TIRTC_DIR=<repo>/tirtc-sdk/esp32p4-idf6.1 build
cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/../../xiaotai_components.cmake")
# The component list and the board directory come from the manifests through
# tools/generate_3_0_config.py; generated/ is committed and checked in CI.
include("${CMAKE_CURRENT_LIST_DIR}/generated/xiaotai_3_0.cmake")
# The firmware version is the repository's VERSION, carried by the generated
# file: the app descriptor, xiaotai_firmware() and the device profile show it.
set(PROJECT_VER "${XIAOTAI_FIRMWARE_VERSION}")
set(XIAOTAI_TIRTC_DIR "" CACHE PATH "Folder with the official TiRTC files (empty: no TiRTC)")
set(XIAOTAI_TIRTC_PACKAGE "esp32p4-idf6.1" CACHE STRING "net/rtc/sources.json entry of those files")
set(components ${XIAOTAI_COMPONENTS})
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;generated/xiaotai_hosted.defaults")
if(XIAOTAI_TIRTC_DIR)
    list(APPEND components xiaotai_rtc_tirtc)
    # ESP-IDF reads main's requirements in a child CMake run that sees the
    # environment, not this cache.
    set(ENV{XIAOTAI_TIRTC_DIR} "${XIAOTAI_TIRTC_DIR}")
    # The settings the archive was built with (newlib, 1000 Hz tick).
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.tirtc")
endif()
xiaotai_components(${components})
set(EXTRA_COMPONENT_DIRS ${XIAOTAI_COMPONENT_DIRS} "${XIAOTAI_REPO}/${XIAOTAI_BOARD_DIR}")
# Build main and what it requires, nothing else of ESP-IDF.
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(waveshare_p4_xiaotai)
