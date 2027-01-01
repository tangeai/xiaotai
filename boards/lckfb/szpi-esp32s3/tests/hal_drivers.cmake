# SPDX-License-Identifier: MIT
# Exercise the same generated wiring in the display and shared bus tests.
set(board "${CMAKE_CURRENT_LIST_DIR}/../board.json")
set(product "${XIAOTAI_ROOT}/products/companion/product.json")
set(gen "${CMAKE_CURRENT_BINARY_DIR}/gen/st7789_pca9557")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${board}" "${product}")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${XIAOTAI_ROOT}/tools/generate_3_0_config.py"
                        --board "${board}" --product "${product}" --out "${gen}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "hal/drivers: cannot generate the board table of ${board}\n${log}")
endif()
set(panel_sources "${gen}/xiaotai_board_gen.c"
    ../adapters/gpio_expander_pca9557.c pca9557/pca9557.c
    ../adapters/display_st7789.c ../adapters/spi_lcd.c)
xiaotai_host_test(hal_st7789_pca9557_display SOURCES tests/szpi_s3_board_display_test.c tests/pcm/board_stub.c
                  ${panel_sources} LINK xiaotai_port INCLUDE_ONLY xiaotai_hal
                  INCLUDE include ../adapters camera/include ../assembly ../../port/esp-idf/include)
target_compile_definitions(hal_st7789_pca9557_display PRIVATE TEST_BOARD_GPIO)
xiaotai_host_test(hal_i2c_bus_concurrency_idf SOURCES tests/i2c_bus_concurrency_idf_test.c tests/pcm/query.c
                  ${panel_sources} ../adapters/i2c_bus.c ${audio_sources}
                  LINK xiaotai_port pthread INCLUDE_ONLY xiaotai_hal
                  INCLUDE include ../adapters camera/include ../assembly ../../port/esp-idf/include)
target_link_options(hal_i2c_bus_concurrency_idf PRIVATE "LINKER:--wrap=xiaotai_chip_query")
