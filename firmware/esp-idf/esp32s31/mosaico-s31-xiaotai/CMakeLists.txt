# ESP32-S31 Mosaico, 3.0 basic build (board boards/espressif/esp-mosaico-v3,
# product products/mosaico-s31-basic). Only ESP-IDF 6.1 knows the esp32s31
# target. This skeleton fixes the partition layout and the board's sdkconfig;
# the 3.0 layers (port/esp-idf, common, hal, net) join as ESP-IDF components in
# the board sample step, which is where the first real IDF 6.1 build happens.
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mosaico_s31_xiaotai)
