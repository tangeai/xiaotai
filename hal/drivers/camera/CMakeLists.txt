# SPDX-License-Identifier: MIT
# CSI sensor setup uses the chip camera queue and shared control bus.
# Encoding uses the HAL adapters and the port codec. Only the portable
# Annex B scanner is shared with the camera component.
# On the ESP32-S3 this component only supplies the DVP camera.
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    set(srcs "${dir}/esp-idf/camera_dvp.c"
             "${dir}/src/h264_scan.c")
    set(native)
    set(backends)
    if(IDF_TARGET STREQUAL "esp32p4")
        list(APPEND srcs "${dir}/esp-idf/camera_csi.c")
    elseif(IDF_TARGET STREQUAL "esp32s3")
        if(CONFIG_CAMERA_PSRAM_DMA)
            message(FATAL_ERROR "The DVP camera requires internal DMA staging: disable CONFIG_CAMERA_PSRAM_DMA")
        endif()
        set(backends XIAOTAI_CAMERA_DVP)
        set(native espressif__esp32-camera)
    endif()
    idf_component_register(
        SRCS ${srcs}
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port xiaotai_hal_drivers
        PRIV_REQUIRES ${native})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${backends})
    return()
endif()
