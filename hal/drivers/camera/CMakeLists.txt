# SPDX-License-Identifier: MIT
# L4 driver of a camera sensor on MIPI CSI behind the P4 image signal processor
# (xiaotai_camera_t), through Espressif's esp_video (V4L2 device). Plain C header
# in include/, the implementation in esp-idf/. Registered as the IDF component
# xiaotai_hal_camera by firmware/esp-idf/xiaotai_components.cmake; its own
# component because only boards with such a camera pull in esp_video
# (espressif/esp_video, pinned by the firmware project). The sensor driver and
# its mode are the firmware project's esp_video / esp_cam_sensor configuration.
#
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
        set(native espressif__esp_video esp_driver_i2c esp_driver_dma)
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
