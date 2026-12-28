# SPDX-License-Identifier: MIT
# L4 device drivers reused across boards: plain C headers in include/ (no
# platform types), one directory per platform. Registered as the IDF component
# xiaotai_hal_drivers by firmware/esp-idf/xiaotai_components.cmake. The AW88298
# codec driver comes from Espressif's component registry
# (espressif/esp_codec_dev), pinned by the firmware project that uses these
# drivers. The SPI LCD part, the ST7789 driver (esp_lcd's own) and the
# SSD1306 OLED part (the repository's own, on the I2C bus API) are always
# built; each registry panel driver only when its controller driver from the
# registry is in the build, that is when the firmware project pins it
# (espressif/esp_lcd_st7796, espressif/esp_lcd_co5300): a registry version
# need not exist for every chip. The echo canceller (echo_canceller.h) is
# esp-sr's AEC when the project pins espressif/esp-sr, a stub otherwise.
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    idf_component_register(
        SRCS "${dir}/esp-idf/i2c_bus.c" "${dir}/esp-idf/audio_es8311.c" "${dir}/../adapters/button_gpio.c"
             "${dir}/gt911/gt911.c"
             "${dir}/es7210/es7210.c"
             "${dir}/pca9557/pca9557.c" "${dir}/es8311/es8311.c" "${dir}/st7789/st7789.c"
             "${dir}/st7701/st7701.c" "${dir}/../adapters/display_st7701.c"
             "${dir}/ft6336/ft6336.c"
             "${dir}/axp2101/axp2101.c"
             "${dir}/ili9342c/ili9342c.c"
             "${dir}/esp-idf/power_gpio.c" "${dir}/../adapters/network_wifi.c" "${dir}/esp-idf/display_spi_lcd.c"
             "${dir}/esp-idf/display_st7789.c" "${dir}/esp-idf/display_ssd1306.c"
             "${dir}/esp-idf/display_ili9342c.c"
             "${dir}/../adapters/touch_gt911.c" "${dir}/../adapters/gpio_expander_pca9557.c"
        INCLUDE_DIRS "${dir}/include" "${dir}/assembly"
        REQUIRES xiaotai_hal xiaotai_port
        PRIV_REQUIRES esp_lcd esp_driver_i2c esp_driver_spi esp_driver_i2s freertos
                      espressif__esp_codec_dev)
    idf_build_get_property(build_components BUILD_COMPONENTS)
    # The echo canceller is esp-sr's when the project pins espressif/esp-sr.
    if("espressif__esp-sr" IN_LIST build_components)
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/echo_canceller_sr.c")
        idf_component_get_property(sr_lib "espressif__esp-sr" COMPONENT_LIB)
        target_link_libraries(${COMPONENT_LIB} PRIVATE ${sr_lib})
    else()
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/echo_canceller_none.c")
    endif()
    foreach(panel st7796 co5300)
        if("espressif__esp_lcd_${panel}" IN_LIST build_components)
            target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/display_${panel}.c")
            idf_component_get_property(lib "espressif__esp_lcd_${panel}" COMPONENT_LIB)
            target_link_libraries(${COMPONENT_LIB} PRIVATE ${lib})
        endif()
    endforeach()
    return()
endif()

# Standalone projects keep their own port and project setup.
if(XIAOTAI_HOST_TESTS)
    xiaotai_host_test(hal_ili9342c SOURCES ili9342c/tests/contract.c ili9342c/ili9342c.c
                      INCLUDE_ONLY xiaotai_port LINK pthread)
    xiaotai_host_test(hal_axp2101 SOURCES axp2101/tests/contract.c axp2101/axp2101.c LINK xiaotai_port)
    xiaotai_host_test(hal_ft6336 SOURCES ft6336/tests/contract.c ft6336/ft6336.c
                      pca9557/pca9557.c LINK xiaotai_port)
    xiaotai_host_test(hal_st7789 SOURCES st7789/tests/contract.c st7789/st7789.c
                      pca9557/pca9557.c LINK xiaotai_port)
    xiaotai_host_test(hal_st7701 SOURCES st7701/tests/contract.c st7701/st7701.c LINK xiaotai_port)
    foreach(model pca9557 es8311)
        xiaotai_host_test(hal_${model} SOURCES ${model}/tests/contract.c ${model}/${model}.c
                          LINK xiaotai_port)
    endforeach()
    xiaotai_host_test(hal_es7210 SOURCES es7210/tests/contract.c es7210/es7210.c LINK xiaotai_port)
    xiaotai_host_test(hal_gt911 SOURCES gt911/tests/contract.c gt911/gt911.c LINK xiaotai_port)
    set(audio_sources tests/pcm/query.c esp-idf/audio_es8311.c es8311/es8311.c es7210/es7210.c ../../port/esp-idf/pcm_idf.c)
    xiaotai_host_test(hal_audio_es8311_idf SOURCES tests/audio_es8311_idf_test.c ${audio_sources}
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include esp-idf tests/audio_es8311_idf
                      assembly tests/pcm ../../port/esp-idf/include)
    xiaotai_host_test(hal_power_gpio_idf SOURCES tests/power_gpio_idf_test.c esp-idf/power_gpio.c
                      ../../boards/espressif/esp-mosaico-v3/board_hooks.c
                      INCLUDE_ONLY xiaotai_port INCLUDE include assembly)
    xiaotai_host_test(hal_display_spi_lcd_idf SOURCES tests/display_spi_lcd_idf_test.c esp-idf/display_spi_lcd.c
                      esp-idf/display_st7789.c esp-idf/display_ili9342c.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include esp-idf assembly tests/display_spi_lcd_idf)
    xiaotai_host_test(hal_display_co5300_idf SOURCES tests/display_co5300_idf_test.c esp-idf/display_co5300.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include esp-idf tests/i2c_bus_idf)
    xiaotai_host_test(hal_display_ssd1306_idf SOURCES tests/display_ssd1306_idf_test.c esp-idf/display_ssd1306.c
                      LINK xiaotai_port INCLUDE_ONLY xiaotai_hal INCLUDE include)
    if(TEST hal_display_ssd1306_idf)
        add_test(NAME hal_display_ssd1306_retained COMMAND hal_display_ssd1306_idf retain)
        set_tests_properties(hal_display_ssd1306_retained PROPERTIES TIMEOUT 10 LABELS drivers)
    endif()
    xiaotai_host_test(hal_camera_unavailable SOURCES tests/camera_unavailable_test.c
                      camera/esp-idf/camera_dvp.c camera/esp-idf/h264_hw.c ../adapters/jpeg_encoder.c
                      LINK xiaotai_port INCLUDE_ONLY xiaotai_hal INCLUDE include camera/include)
    xiaotai_host_test(hal_camera_csi_idf SOURCES tests/camera_csi_idf_test.c camera/esp-idf/camera_csi.c
                      LINK pthread INCLUDE_ONLY xiaotai_hal xiaotai_port
                      INCLUDE include esp-idf camera/include assembly tests/camera_idf)
    xiaotai_host_test(hal_camera_csi_idf_unicore SOURCES tests/camera_csi_idf_test.c camera/esp-idf/camera_csi.c
                      LINK pthread INCLUDE_ONLY xiaotai_hal xiaotai_port
                      INCLUDE include esp-idf camera/include assembly tests/camera_idf)
    target_compile_definitions(hal_camera_csi_idf_unicore PRIVATE portNUM_PROCESSORS=1)
    xiaotai_host_test(hal_h264_hw_idf SOURCES tests/h264_hw_idf_test.c camera/esp-idf/h264_hw.c
                      camera/src/h264_scan.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port
                      INCLUDE include camera/include camera/src assembly tests/camera_idf)
    target_compile_definitions(hal_h264_hw_idf PRIVATE XIAOTAI_CAMERA_H264_HW)
    xiaotai_host_test(hal_waveshare_c6_amoled_hooks SOURCES tests/waveshare_c6_amoled_hooks_test.c
                      ../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board_hooks.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include)
    # The board table under test comes from board.json at configure time; it is not committed.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(szpi_board "${XIAOTAI_ROOT}/boards/lckfb/szpi-esp32s3/board.json")
    set(szpi_gen "${CMAKE_CURRENT_BINARY_DIR}/gen/szpi-esp32s3")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${szpi_board}")
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${XIAOTAI_ROOT}/tools/generate_3_0_config.py"
                            --board "${szpi_board}" --product "${XIAOTAI_ROOT}/products/companion/product.json"
                            --out "${szpi_gen}"
                    RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "hal/drivers: cannot generate the board table of ${szpi_board}\n${log}")
    endif()
    xiaotai_host_test(hal_szpi_s3_board_display SOURCES tests/szpi_s3_board_display_test.c tests/pcm/board_stub.c
                      "${szpi_gen}/xiaotai_board_gen.c"
                      ../adapters/gpio_expander_pca9557.c pca9557/pca9557.c
                      esp-idf/display_st7789.c esp-idf/display_spi_lcd.c
                      LINK xiaotai_port INCLUDE_ONLY xiaotai_hal
                      INCLUDE include esp-idf camera/include tests/display_spi_lcd_idf assembly ../../port/esp-idf/include)
    target_compile_definitions(hal_szpi_s3_board_display PRIVATE TEST_BOARD_GPIO)
    xiaotai_host_test(hal_i2c_bus_concurrency_idf SOURCES tests/i2c_bus_concurrency_idf_test.c
                      "${szpi_gen}/xiaotai_board_gen.c"
                      ../adapters/gpio_expander_pca9557.c pca9557/pca9557.c
                      esp-idf/i2c_bus.c esp-idf/display_st7789.c esp-idf/display_spi_lcd.c ${audio_sources}
                      LINK xiaotai_port pthread INCLUDE_ONLY xiaotai_hal
                      INCLUDE include esp-idf camera/include tests/i2c_bus_idf
                      assembly tests/pcm ../../port/esp-idf/include)
endif()
