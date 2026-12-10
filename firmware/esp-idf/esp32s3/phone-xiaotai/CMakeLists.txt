cmake_minimum_required(VERSION 3.16)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
set(PROJECT_VER "2.1.5")
include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/cmake/xiaotai_build_version.cmake")
set(XIAOTAI_BOARD_VARIANT "ssd1306" CACHE STRING "Custom phone board variant")
if(NOT XIAOTAI_BOARD_VARIANT STREQUAL "ssd1306")
    message(FATAL_ERROR "Custom ESP32-S3 phone supports only ssd1306")
endif()

set(TIRTC_SDK_DIR "${XIAOTAI_REPO_ROOT}/platforms/esp-idf/third_party/tirtc/esp32s3"
    CACHE PATH "TiRTC ESP32-S3 SDK root")
list(APPEND EXTRA_COMPONENT_DIRS
    "${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/tirtc_sdk"
    "${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_ota")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(custom_esp32s3_phone_xiaotai)

find_program(XIAOTAI_BASH bash REQUIRED)
add_custom_command(TARGET ${CMAKE_PROJECT_NAME}.elf POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E env "CROSS_NM=${CMAKE_NM}"
        "${XIAOTAI_BASH}" "${XIAOTAI_REPO_ROOT}/tools/check_esp_idf_i2c_driver_family.sh"
        "$<TARGET_FILE:${CMAKE_PROJECT_NAME}.elf>"
    VERBATIM)
