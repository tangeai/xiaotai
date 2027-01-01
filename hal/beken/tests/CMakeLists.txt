# SPDX-License-Identifier: MIT
# Host ASan+UBSan tests for hal/beken/ adapters against both BK7258 board
# topologies (single ST7789 + FT6336 touch vs dual-eye GC9D01 + no touch).
set(_bk_hal_dir "${CMAKE_CURRENT_LIST_DIR}/..")
set(_bk_drv_dir "${CMAKE_CURRENT_LIST_DIR}/../../drivers")
set(_bk_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/gen")

find_package(Python3 REQUIRED COMPONENTS Interpreter)

foreach(_case single_touch dual_eye)
    if(_case STREQUAL "single_touch")
        set(_board "${XIAOTAI_ROOT}/boards/schema/fixtures/lckfb-bk7258-v3.json")
        set(_dual_flag 0)
    else()
        set(_board "${XIAOTAI_ROOT}/boards/schema/fixtures/mgkfb-bk7258-v3.json")
        set(_dual_flag 1)
    endif()
    set(_out "${_bk_gen_dir}/${_case}")
    file(MAKE_DIRECTORY "${_out}")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -c
                "import json, sys; from pathlib import Path; sys.path.insert(0, sys.argv[1]); from firmware import board_codegen; import generate_3_0_config as g; b = json.loads(Path(sys.argv[2]).read_text(encoding='utf-8')); Path(sys.argv[3]).write_bytes(board_codegen.managed_header(b, g.c_string))"
                "${XIAOTAI_ROOT}/tools" "${_board}" "${_out}/xiaotai_sdk_managed.h"
        RESULT_VARIABLE _rc
    )
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "hal/beken/tests: failed to generate xiaotai_sdk_managed.h for ${_case}")
    endif()

    xiaotai_host_test(hal_beken_${_case}
        SOURCES
            beken_hal_test.c
            "${_bk_hal_dir}/beken_sdk_ops.c"
            "${_bk_hal_dir}/beken_sdk_ops_audio.c"
            "${_bk_hal_dir}/beken_sdk_ops_camera.c"
            "${_bk_hal_dir}/dual_eye_split.c"
            "${_bk_hal_dir}/../adapters/button_gpio.c"
            "${_bk_hal_dir}/../adapters/network_wifi.c"
            "${_bk_drv_dir}/st7789/st7789.c"
            "${_bk_drv_dir}/ft6336/ft6336.c"
        LINK xiaotai_port
        INCLUDE_ONLY xiaotai_hal
        INCLUDE
            "${_out}"
            "${_bk_hal_dir}"
            "${_bk_drv_dir}/include"
            "${_bk_drv_dir}/st7789"
            "${_bk_drv_dir}/ft6336"
    )
    target_compile_definitions(hal_beken_${_case} PRIVATE
        XIAOTAI_BEKEN_HAL_TEST=1
        XIAOTAI_BEKEN_SPLIT_OPS=1
        XIAOTAI_BUTTON_GPIO_TEST=1
        XIAOTAI_NETWORK_WIFI_TEST=1
        TEST_DUAL_EYE=${_dual_flag}
    )
endforeach()

xiaotai_host_test(hal_beken_aec
    SOURCES
        beken_aec_test.c
        "${_bk_hal_dir}/../src/audio_aec.c"
        "${_bk_hal_dir}/audio_aec_bk.c"
        "${XIAOTAI_ROOT}/port/beken/codec.c"
    LINK xiaotai_hal xiaotai_port
    INCLUDE
        "${_bk_hal_dir}"
        "${XIAOTAI_ROOT}/port/beken"
        "${XIAOTAI_ROOT}/port/beken/tests/mock_armino"
)
target_compile_definitions(hal_beken_aec PRIVATE
    XIAOTAI_AUDIO_AEC=1
    XIAOTAI_BEKEN_HOST_TEST=1
)
