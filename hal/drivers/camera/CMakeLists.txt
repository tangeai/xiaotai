# SPDX-License-Identifier: MIT
# L4 driver of a camera sensor on MIPI CSI behind the P4 image signal processor
# (xiaotai_camera_t), through Espressif's esp_video (V4L2 device). Plain C header
# in include/, the implementation in esp-idf/. Registered as the IDF component
# xiaotai_hal_camera by firmware/esp-idf/xiaotai_components.cmake; its own
# component because only boards with such a camera pull in esp_video
# (espressif/esp_video, pinned by the firmware project). The sensor driver and
# its mode are the firmware project's esp_video / esp_cam_sensor configuration.
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    idf_component_register(
        SRCS "${dir}/esp-idf/camera_csi.c"
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port xiaotai_hal_drivers
        PRIV_REQUIRES espressif__esp_video esp_driver_i2c esp_driver_dma esp_mm)
    return()
endif()
