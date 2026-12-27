# SPDX-License-Identifier: MIT
# L4 driver of a camera sensor on MIPI CSI behind the P4 image signal processor
# (xiaotai_camera_t), through Espressif's esp_video (V4L2 device). Plain C header
# in include/, the implementation in esp-idf/. Registered as the IDF component
# xiaotai_hal_camera by firmware/esp-idf/xiaotai_components.cmake; its own
# component because only boards with such a camera pull in esp_video
# (espressif/esp_video, pinned by the firmware project). The sensor driver and
# its mode are the firmware project's esp_video / esp_cam_sensor configuration.
#
# The chip's hardware H.264 encoder (xiaotai/drivers/h264_encoder.h) sits here
# too: it reads the camera's frames as they come. On the ESP32-P4 it goes
# through espressif/esp_h264 (pulled in by esp_video for that chip, version in
# the firmware project's dependencies.lock); elsewhere it reports "not
# supported". The NAL count (src/h264_scan.c) is plain C.
#
# On the ESP32-S3 the same component holds the parallel (DVP) camera port
# (xiaotai/drivers/camera_dvp.h, through espressif/esp32-camera) and a
# software JPEG encoder for its frames (xiaotai/drivers/jpeg_encoder.h,
# through espressif/esp_new_jpeg): MJPEG video. Both are pinned by the
# firmware project; elsewhere they report "not supported".
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    set(srcs "${dir}/esp-idf/h264_hw.c" "${dir}/esp-idf/camera_dvp.c" "${dir}/esp-idf/jpeg_sw.c"
             "${dir}/src/h264_scan.c")
    set(native)
    set(backends)
    if(IDF_TARGET STREQUAL "esp32p4")
        set(backends XIAOTAI_CAMERA_H264_HW)
        list(APPEND srcs "${dir}/esp-idf/camera_csi.c")
        set(native espressif__esp_video esp_driver_i2c esp_driver_dma esp_mm espressif__esp_h264)
    elseif(IDF_TARGET STREQUAL "esp32s3")
        if(CONFIG_CAMERA_PSRAM_DMA)
            message(FATAL_ERROR "The DVP camera requires internal DMA staging: disable CONFIG_CAMERA_PSRAM_DMA")
        endif()
        set(backends XIAOTAI_CAMERA_DVP XIAOTAI_CAMERA_JPEG_SW)
        set(native espressif__esp32-camera espressif__esp_new_jpeg)
    endif()
    idf_component_register(
        SRCS ${srcs}
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port xiaotai_hal_drivers
        PRIV_REQUIRES ${native})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${backends})
    return()
endif()
