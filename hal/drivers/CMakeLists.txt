# SPDX-License-Identifier: MIT
# The IDF component links the selected HAL adapters and portable controls.
# Only the optional chip-select fallback remains in esp-idf/.
# Panel protocols are selected through the optional SPI 1.1 table.
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    idf_component_register(
        SRCS "${dir}/../adapters/i2c_bus.c" "${dir}/../adapters/audio_es8311.c" "${dir}/../adapters/button_gpio.c"
             "${dir}/esp-idf/display_spi_lcd.c"
             "${dir}/gt911/gt911.c"
             "${dir}/xl9555/xl9555.c"
             "${dir}/ch422g/ch422g.c"
             "${dir}/es7210/es7210.c"
             "${dir}/aw88298/aw88298.c"
             "${dir}/wm8960/wm8960.c"
             "${dir}/es8389/es8389.c"
             "${dir}/pca9557/pca9557.c" "${dir}/es8311/es8311.c" "${dir}/st7789/st7789.c"
             "${dir}/st7701/st7701.c" "${dir}/../adapters/display_st7701.c"
             "${dir}/jd9165/jd9165.c"
             "${dir}/ft6336/ft6336.c"
             "${dir}/ov5647/ov5647.c"
             "${dir}/cst820/cst820.c"
             "${dir}/cst92xx/cst92xx.c"
             "${dir}/axp2101/axp2101.c"
             "${dir}/ili9341/ili9341.c"
             "${dir}/ili9342c/ili9342c.c"
             "${dir}/st7735/st7735.c"
             "${dir}/st7796/st7796.c"
             "${dir}/co5300/co5300.c"
             "${dir}/sh1106/sh1106.c"
             "${dir}/ssd1306/ssd1306.c"
             "${dir}/pcf85063/pcf85063.c"
             "${dir}/gc9a01/gc9a01.c"
             "${dir}/../adapters/power_gpio.c" "${dir}/../adapters/network_wifi.c" "${dir}/../adapters/spi_lcd.c"
             "${dir}/../adapters/display_st7789.c" "${dir}/../adapters/display_ssd1306.c"
             "${dir}/../adapters/display_ili9342c.c"
             "${dir}/../adapters/display_st7796.c" "${dir}/../adapters/display_co5300.c"
             "${dir}/../adapters/touch_gt911.c" "${dir}/../adapters/gpio_expander_pca9557.c"
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port
        PRIV_REQUIRES freertos)
    target_sources(${COMPONENT_LIB} PRIVATE "${dir}/../adapters/echo_canceller.c")
    return()
endif()

# Standalone projects keep their own port and project setup.
if(XIAOTAI_HOST_TESTS)
    xiaotai_host_test(hal_display_fault_replay SOURCES tests/display_fault_replay.c
                      ili9342c/ili9342c.c st7789/st7789.c st7796/st7796.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_ili9341 SOURCES ili9341/tests/contract.c ili9341/ili9341.c
                      INCLUDE_ONLY xiaotai_port LINK pthread)
    xiaotai_host_test(hal_sc2336 SOURCES sc2336/tests/contract.c sc2336/sc2336.c LINK xiaotai_port)
    xiaotai_host_test(hal_st7735 SOURCES st7735/tests/contract.c st7735/st7735.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_st7796 SOURCES st7796/tests/contract.c st7796/st7796.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_co5300 SOURCES co5300/tests/contract.c co5300/co5300.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_sh1106 SOURCES sh1106/tests/contract.c sh1106/sh1106.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_ssd1306 SOURCES ssd1306/tests/contract.c ssd1306/ssd1306.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_gc9a01 SOURCES gc9a01/tests/contract.c gc9a01/gc9a01.c
                      INCLUDE_ONLY xiaotai_port LINK pthread)
    xiaotai_host_test(hal_xl9555 SOURCES xl9555/tests/contract.c xl9555/xl9555.c INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_ch422g SOURCES ch422g/tests/contract.c ch422g/ch422g.c LINK xiaotai_port)
    xiaotai_host_test(hal_cst820 SOURCES cst820/tests/contract.c cst820/cst820.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_cst92xx SOURCES cst92xx/tests/contract.c cst92xx/cst92xx.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_ili9342c SOURCES ili9342c/tests/contract.c ili9342c/ili9342c.c
                      INCLUDE_ONLY xiaotai_port LINK pthread)
    xiaotai_host_test(hal_axp2101 SOURCES axp2101/tests/contract.c axp2101/axp2101.c LINK xiaotai_port)
    xiaotai_host_test(hal_ov5647 SOURCES ov5647/tests/contract.c ov5647/ov5647.c LINK xiaotai_port)
    xiaotai_host_test(hal_rx8025t SOURCES rx8025t/tests/contract.c rx8025t/rx8025t.c LINK xiaotai_port)
    xiaotai_host_test(hal_pcf85063 SOURCES pcf85063/tests/contract.c pcf85063/pcf85063.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_qmi8658 SOURCES qmi8658/tests/contract.c qmi8658/qmi8658.c LINK xiaotai_port)
    xiaotai_host_test(hal_ft6336 SOURCES ft6336/tests/contract.c ft6336/ft6336.c
                      pca9557/pca9557.c LINK xiaotai_port)
    xiaotai_host_test(hal_st7789 SOURCES st7789/tests/contract.c st7789/st7789.c
                      pca9557/pca9557.c LINK xiaotai_port)
    xiaotai_host_test(hal_st7701 SOURCES st7701/tests/contract.c st7701/st7701.c LINK xiaotai_port)
    xiaotai_host_test(hal_jd9165 SOURCES jd9165/tests/contract.c jd9165/jd9165.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_aw9523 SOURCES aw9523/tests/contract.c aw9523/aw9523.c LINK xiaotai_port)
    xiaotai_host_test(hal_pca9557 SOURCES pca9557/tests/contract.c pca9557/pca9557.c LINK xiaotai_port)
    xiaotai_host_test(hal_tca9554 SOURCES tca9554/tests/contract.c tca9554/tca9554.c LINK xiaotai_port)
    xiaotai_host_test(hal_es8311 SOURCES es8311/tests/contract.c es8311/es8311.c LINK xiaotai_port)
    xiaotai_host_test(hal_es8374 SOURCES es8374/tests/contract.c es8374/es8374.c LINK xiaotai_port)
    xiaotai_host_test(hal_es8388 SOURCES es8388/tests/contract.c es8388/es8388.c INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_es8389 SOURCES es8389/tests/contract.c es8389/es8389.c LINK xiaotai_port)
    xiaotai_host_test(hal_es7210 SOURCES es7210/tests/contract.c es7210/es7210.c LINK xiaotai_port)
    xiaotai_host_test(hal_wm8960 SOURCES wm8960/tests/contract.c wm8960/wm8960.c INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_aw88298 SOURCES aw88298/tests/contract.c aw88298/aw88298.c
                      INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_gt911 SOURCES gt911/tests/contract.c gt911/gt911.c LINK xiaotai_port)
    xiaotai_host_test(hal_gc0308 SOURCES gc0308/tests/contract.c gc0308/gc0308.c LINK xiaotai_port)
    set(audio_sources ../adapters/audio_es8311.c es8311/es8311.c es7210/es7210.c es8389/es8389.c)
    xiaotai_host_test(hal_audio_es8311_idf SOURCES tests/audio_es8311_idf_test.c ${audio_sources}
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include ../adapters ../assembly LINK pthread)
    xiaotai_host_test(hal_display_spi_lcd_idf SOURCES tests/display_spi_lcd_idf_test.c ../adapters/spi_lcd.c
                      ../adapters/display_st7789.c ../adapters/display_st7796.c ../adapters/display_ili9342c.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include ../adapters ../assembly)
    xiaotai_host_test(hal_display_co5300_idf SOURCES tests/display_co5300_idf_test.c ../adapters/display_co5300.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include ../adapters ../assembly)
    xiaotai_host_test(hal_display_ssd1306_idf SOURCES tests/display_ssd1306_idf_test.c ../adapters/display_ssd1306.c
                      LINK xiaotai_port INCLUDE_ONLY xiaotai_hal INCLUDE include)
    if(TEST hal_display_ssd1306_idf)
        add_test(NAME hal_display_ssd1306_retained COMMAND hal_display_ssd1306_idf retain)
        set_tests_properties(hal_display_ssd1306_retained PROPERTIES TIMEOUT 10 LABELS drivers)
    endif()
    xiaotai_host_test(hal_gc2145 SOURCES gc2145/tests/contract.c gc2145/gc2145.c INCLUDE_ONLY xiaotai_port)
    xiaotai_host_test(hal_camera_dvp SOURCES tests/camera_dvp_test.c ../adapters/camera_dvp.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include camera/include ../assembly)
    xiaotai_host_test(hal_camera_unavailable SOURCES tests/camera_unavailable_test.c
                      ../adapters/camera_dvp.c camera/src/h264_scan.c
                      ../adapters/h264_encoder.c ../adapters/jpeg_encoder.c
                      LINK xiaotai_port INCLUDE_ONLY xiaotai_hal INCLUDE include camera/include camera/src ../assembly)
    xiaotai_host_test(hal_camera_csi SOURCES tests/camera_csi_test.c ../adapters/camera_csi.c
                      INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include camera/include ../assembly)
    xiaotai_host_test(hal_i2c_adapter SOURCES tests/i2c_adapter_test.c ../adapters/i2c_bus.c
                      LINK xiaotai_port INCLUDE include ../adapters ../assembly)

    # Pin-specific regressions belong to the board that supplies their wiring.
    # A new board using the same drivers needs no test registration.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    function(xiaotai_register_driver_tests test_file)
        # Keep each fixture's generator inputs and source lists local.
        include("${test_file}")
    endfunction()
    file(GLOB board_tests CONFIGURE_DEPENDS "${XIAOTAI_ROOT}/boards/*/*/tests/hal_drivers.cmake")
    foreach(board_test IN LISTS board_tests)
        xiaotai_register_driver_tests("${board_test}")
    endforeach()
    if(XIAOTAI_HOST_SANITIZE)
        add_test(NAME hal_board_discovery COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/board_discovery_test.py")
        set_tests_properties(hal_board_discovery PROPERTIES TIMEOUT 60 LABELS drivers)
    endif()
endif()
