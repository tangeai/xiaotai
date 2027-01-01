# SPDX-License-Identifier: MIT
# CSI sensor setup uses the chip camera queue and shared control bus.
# Encoding uses the HAL adapters and the port codec. Only the portable
# Annex B scanner is shared with the camera component.
# On the ESP32-S3 this component only supplies the DVP camera.
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    set(srcs "${dir}/../../adapters/camera_dvp.c"
             "${dir}/src/h264_scan.c")
    if(IDF_TARGET STREQUAL "esp32p4")
        list(APPEND srcs "${dir}/../../adapters/camera_csi.c")
    endif()
    idf_component_register(
        SRCS ${srcs}
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port xiaotai_hal_drivers)
    return()
endif()
