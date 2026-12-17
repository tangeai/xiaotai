# SPDX-License-Identifier: MIT
# L4 device drivers reused across boards: plain C headers in include/ (no
# platform types), one directory per platform. Registered as the IDF component
# xiaotai_hal_drivers by firmware/esp-idf/xiaotai_components.cmake. The ST7796
# controller and the ES8311 codec driver come from Espressif's component registry
# (espressif/esp_lcd_st7796, espressif/esp_codec_dev), pinned by the firmware
# project that uses these drivers.
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    idf_component_register(
        SRCS "${dir}/esp-idf/i2c_bus.c" "${dir}/esp-idf/display_st7796.c" "${dir}/esp-idf/audio_es8311.c"
             "${dir}/esp-idf/button_gpio.c"
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port
        PRIV_REQUIRES esp_lcd esp_driver_i2c esp_driver_spi esp_driver_gpio esp_driver_ledc esp_driver_i2s freertos
                      espressif__esp_lcd_st7796 espressif__esp_codec_dev)
    return()
endif()
