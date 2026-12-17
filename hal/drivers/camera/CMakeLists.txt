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
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    set(h264)
    if(IDF_TARGET STREQUAL "esp32p4")
        set(h264 espressif__esp_h264)
    endif()
    idf_component_register(
        SRCS "${dir}/esp-idf/camera_csi.c" "${dir}/esp-idf/h264_hw.c" "${dir}/src/h264_scan.c"
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port xiaotai_hal_drivers
        PRIV_REQUIRES espressif__esp_video esp_driver_i2c esp_driver_dma esp_mm ${h264})
    return()
endif()
