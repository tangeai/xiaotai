# SPDX-License-Identifier: MIT
# Test assertions also exercise the API. Keep them active in Release without
# changing NDEBUG for production sources compiled into the same executables.
file(GLOB hal_test_sources "${CMAKE_CURRENT_SOURCE_DIR}/*.c")
set_property(SOURCE ${hal_test_sources} APPEND PROPERTY COMPILE_OPTIONS -UNDEBUG)

# The query layer over a stub board: once with a board whose bring-up
# succeeds, once with one whose bring-up fails.
xiaotai_host_test(hal_queries SOURCES hal_test.c audio_aec_contract.c audio_handoff_contract.c
                  video_encoder_contract.c video_decoder_contract.c display_st7701_contract.c
                  tensor_contract.c
                  LINK xiaotai_hal INCLUDE ../drivers/include)
xiaotai_host_test(hal_init_failure SOURCES hal_test.c LINK xiaotai_hal)
target_compile_definitions(hal_init_failure PRIVATE HAL_TEST_FAIL=1)

xiaotai_host_test(hal_video_encoder SOURCES video_encoder_test.c ../adapters/jpeg_encoder.c
                  ../src/video_encoder.c LINK xiaotai_hal)
xiaotai_enable_video_camera(hal_video_encoder)

xiaotai_host_test(hal_video_encoder_jpeg_hw SOURCES video_encoder_test.c ../adapters/jpeg_encoder.c
                  ../src/video_encoder.c LINK xiaotai_hal)
xiaotai_enable_video_camera(hal_video_encoder_jpeg_hw)
target_compile_definitions(hal_video_encoder_jpeg_hw PRIVATE XIAOTAI_VIDEO_ENCODER_JPEG_HW=1)
target_include_directories(hal_video_encoder_jpeg_hw PRIVATE "${aec_dir}")

xiaotai_host_test(hal_video_encoder_jpeg_hw_only SOURCES video_encoder_test.c
                  ../src/video_encoder.c LINK xiaotai_hal)
target_compile_definitions(hal_video_encoder_jpeg_hw_only PRIVATE XIAOTAI_VIDEO_ENCODER_JPEG_HW=1)
target_include_directories(hal_video_encoder_jpeg_hw_only PRIVATE "${aec_dir}")

xiaotai_host_test(hal_video_decoder SOURCES video_decoder_test.c LINK xiaotai_hal)
target_sources(hal_video_decoder PRIVATE ../src/video_decoder.c)
target_compile_definitions(hal_video_decoder PRIVATE XIAOTAI_VIDEO_DECODER=1)
target_include_directories(hal_video_decoder PRIVATE "${aec_dir}")

xiaotai_host_test(hal_live_display_prewarm SOURCES live_display_prewarm_test.c
                  ../src/live_display.c ../src/video_decoder.c
                  LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework)
target_compile_definitions(hal_live_display_prewarm PRIVATE
                           XIAOTAI_HAL_LIVE_TEST=1 XIAOTAI_VIDEO_DECODER=1)
target_include_directories(hal_live_display_prewarm PRIVATE "${aec_dir}")

xiaotai_host_test(hal_live_ppa_bounds SOURCES live_ppa_bounds_test.c
                  ../src/live_display.c ../src/video_decoder.c ../src/hal.c
                  LINK xiaotai_framework xiaotai_port INCLUDE ../include "${aec_dir}")
target_link_options(hal_live_ppa_bounds PRIVATE LINKER:--wrap=xiaotai_framework_active LINKER:--wrap=xiaotai_time_us
                    LINKER:--wrap=xiaotai_mutex_lock LINKER:--wrap=xiaotai_log_enabled)
target_compile_definitions(hal_live_ppa_bounds PRIVATE
                           XIAOTAI_HAL_LIVE_TEST=1 XIAOTAI_VIDEO_PPA=1)

xiaotai_host_test(hal_audio_aec SOURCES audio_aec_test.c LINK xiaotai_hal)
target_sources(hal_audio_aec PRIVATE ../src/audio_aec.c)
target_compile_definitions(hal_audio_aec PRIVATE XIAOTAI_AUDIO_AEC=1)
target_include_directories(hal_audio_aec PRIVATE "${aec_dir}")

foreach(case
        "hal_live_display:0"
        "hal_live_display_no_swap:1"
        "hal_live_display_headless_key:2"
        "hal_live_display_headless_empty:3"
        "hal_live_display_rollback:4"
        "hal_live_display_board_fail:5"
        "hal_live_display_standalone_touch:6"
        "hal_live_display_multi_key_no_touch:7")
    string(REPLACE ":" ";" pair "${case}")
    list(GET pair 0 target)
    list(GET pair 1 mode)
    xiaotai_host_test(${target} SOURCES live_display_test.c LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework)
    target_compile_definitions(${target} PRIVATE LIVE_DISPLAY_MODE=${mode})
endforeach()
target_link_options(hal_live_display PRIVATE "LINKER:--wrap=xiaotai_task_wait_notify")
target_link_options(hal_live_display_rollback PRIVATE "LINKER:--wrap=xiaotai_task_create")

xiaotai_host_test(hal_live_display_rotation SOURCES live_display_test.c
                  ../adapters/display_st7701.c ../drivers/st7701/st7701.c
                  LINK xiaotai_hal xiaotai_port INCLUDE_ONLY xiaotai_framework INCLUDE ../drivers/include)
target_compile_definitions(hal_live_display_rotation PRIVATE LIVE_DISPLAY_MODE=8)

# A key edge and a touch error in one poll(), once per touch entry.
foreach(entry "hal_live_key_touch_error:0" "hal_live_key_touch_error_standalone:1")
    string(REPLACE ":" ";" pair "${entry}")
    list(GET pair 0 target)
    list(GET pair 1 standalone)
    xiaotai_host_test(${target} SOURCES live_key_touch_error_test.c LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework)
    target_compile_definitions(${target} PRIVATE STANDALONE_TOUCH=${standalone})
endforeach()

xiaotai_host_test(hal_display_st7701 SOURCES display_st7701_test.c display_st7701_contract.c
                  ../adapters/display_st7701.c ../drivers/st7701/st7701.c ../src/live_display.c
                  "${aec_dir}/ppa_idf.c" "${aec_dir}/tests/ppa_idf_test.c"
                  LINK xiaotai_hal xiaotai_port INCLUDE_ONLY xiaotai_framework
                  INCLUDE ../drivers/include ../assembly "${aec_dir}" "${aec_dir}/tests/ppa_idf")
target_compile_definitions(hal_display_st7701 PRIVATE XIAOTAI_HAL_STRIP_TEST=1 XIAOTAI_HAL_LIVE_TEST=1
                           XIAOTAI_VIDEO_PPA=1 XIAOTAI_PPA_TEST=1 XIAOTAI_PPA_MOCK_ONLY=1)
xiaotai_host_test(hal_display_ili9342c_contract SOURCES display_ili9342c_contract.c
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
xiaotai_host_test(hal_audio_es8311_contract SOURCES audio_es8311_contract.c
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
xiaotai_host_test(hal_audio_es8389_contract SOURCES audio_es8389_contract.c
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
xiaotai_host_test(hal_audio_aw88298_contract SOURCES audio_aw88298_contract.c
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
xiaotai_host_test(hal_audio_inmp441_max98357a_contract SOURCES audio_inmp441_max98357a_contract.c
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
xiaotai_host_test(hal_touch_gt911_contract SOURCES touch_gt911_contract.c
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
xiaotai_host_test(hal_gpio_expander_pca9557_contract SOURCES gpio_expander_pca9557_contract.c
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
xiaotai_host_test(hal_touch_gt911 SOURCES touch_gt911_test.c ../adapters/touch_gt911.c
                  ../drivers/gt911/gt911.c LINK xiaotai_hal xiaotai_port
                  INCLUDE ../drivers/include ../adapters)
target_compile_definitions(hal_touch_gt911 PRIVATE XIAOTAI_HAL_TOUCH_GT911_TEST=1)
xiaotai_host_test(hal_gpio_expander_pca9557 SOURCES gpio_expander_pca9557_test.c ../adapters/gpio_expander_pca9557.c
                  ../drivers/pca9557/pca9557.c LINK xiaotai_port pthread
                  INCLUDE ../drivers/include ../adapters)
xiaotai_host_test(hal_button_gpio SOURCES button_gpio_test.c ../adapters/button_gpio.c
                  LINK xiaotai_hal xiaotai_port INCLUDE_ONLY xiaotai_framework INCLUDE ../drivers/include)
target_compile_definitions(hal_button_gpio PRIVATE XIAOTAI_BUTTON_GPIO_TEST=1)

# Test-only board selection. Consume the same SDK facts as generated boards.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(byle_sample "${XIAOTAI_ROOT}/boards/byle/ace86s-baseboard-v3/board.sample.json")
set(byle_header "${CMAKE_CURRENT_BINARY_DIR}/byle/xiaotai_sdk_managed.h")
add_custom_command(OUTPUT "${byle_header}"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/byle_input_sample.py"
            "${byle_sample}" "${byle_header}"
    DEPENDS byle_input_sample.py "${byle_sample}" "${XIAOTAI_ROOT}/tools/firmware/board_codegen.py"
            "${XIAOTAI_ROOT}/tools/generate_3_0_config.py"
    VERBATIM)
add_custom_target(hal_byle_sample DEPENDS "${byle_header}")

xiaotai_host_test(hal_byle_input
    SOURCES byle_input_test.c ../src/live_display.c ../adapters/button_gpio.c
            ../../port/byle/gpio.c
    TIMEOUT 15 LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework
    INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/byle" ../src ../drivers/include
            ../../port/byle/include ../../port/byle/tests ../../port/common)
target_compile_definitions(hal_byle_input PRIVATE XIAOTAI_BYLE_GPIO_SDK_HEADER="mock_gpio.h"
    xiaotai_time_us=pb1_time_us xiaotai_delay_ms=pb1_delay_ms)
add_dependencies(hal_byle_input hal_byle_sample)

xiaotai_host_test(hal_byle_pcm
    SOURCES byle_pcm_test.c
    TIMEOUT 15 LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework
    INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/byle" ../src ../adapters)
add_dependencies(hal_byle_pcm hal_byle_sample)

# Exercise the real port query both with and without its PCM provider.
xiaotai_host_test(hal_byle_audio
    SOURCES byle_audio_test.c ../../port/byle/gpio.c
    TIMEOUT 15 LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework
    INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/byle" ../src ../adapters
            ../../port/byle/include ../../port/byle/tests ../../port/common)
xiaotai_host_test(hal_byle_audio_off
    SOURCES byle_audio_test.c ../../port/byle/gpio.c
    TIMEOUT 15 LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework
    INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/byle" ../src ../adapters
            ../../port/byle/include ../../port/byle/tests ../../port/common)
foreach(target hal_byle_audio hal_byle_audio_off)
    target_compile_definitions(${target} PRIVATE XIAOTAI_BYLE_GPIO_SDK_HEADER="mock_gpio.h")
    add_dependencies(${target} hal_byle_sample)
endforeach()
target_sources(hal_byle_audio PRIVATE ../../port/byle/pcm.c)
target_compile_definitions(hal_byle_audio PRIVATE XIAOTAI_BYLE_PCM=1
    XIAOTAI_BYLE_PCM_SDK_HEADER="mock_pcm.h"
    xiaotai_signal_take=test_signal_take xiaotai_time_us=test_time_us)
if(TEST hal_byle_audio)
    add_test(NAME hal_byle_audio_unadmitted COMMAND hal_byle_audio denied)
    add_test(NAME hal_byle_audio_retry COMMAND hal_byle_audio retry)
    add_test(NAME hal_byle_audio_error COMMAND hal_byle_audio error)
    add_test(NAME hal_byle_audio_small COMMAND hal_byle_audio small)
    add_test(NAME hal_byle_audio_gap COMMAND hal_byle_audio gap)
    add_test(NAME hal_byle_audio_reopen COMMAND hal_byle_audio reopen)
    add_test(NAME hal_byle_audio_reference48 COMMAND hal_byle_audio reference48)
    set_tests_properties(hal_byle_audio_reference48 PROPERTIES LABELS hal TIMEOUT 15)
    set_tests_properties(hal_byle_audio_unadmitted hal_byle_audio_retry hal_byle_audio_error
        hal_byle_audio_small hal_byle_audio_gap hal_byle_audio_reopen PROPERTIES LABELS hal TIMEOUT 15)
endif()

if(TEST hal_byle_input)
    foreach(start held timeout busy)
        add_test(NAME hal_byle_input_${start} COMMAND hal_byle_input ${start})
        set_tests_properties(hal_byle_input_${start} PROPERTIES LABELS hal TIMEOUT 15)
    endforeach()
endif()

xiaotai_host_test(hal_ota_writer SOURCES ota_writer_test.c ../adapters/ota_writer.c ../adapters/ota_observer.c
                  INCLUDE_ONLY xiaotai_framework xiaotai_port)
if(TEST hal_ota_writer)
    foreach(outcome confirmed rollback prepared missing stale cleanup)
        add_test(NAME hal_ota_boot_${outcome} COMMAND hal_ota_writer ${outcome})
        set_tests_properties(hal_ota_boot_${outcome} PROPERTIES LABELS hal TIMEOUT 15)
    endforeach()
endif()

xiaotai_host_test(hal_network_wifi SOURCES network_wifi_test.c ../adapters/network_wifi.c
                  LINK xiaotai_hal xiaotai_port INCLUDE ../drivers/include)
target_compile_definitions(hal_network_wifi PRIVATE XIAOTAI_NETWORK_WIFI_TEST=1)

# The test binds synthetic devices to the standard Linux stream provider.
# Keep the optional symbols and compile flags local to this executable.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(hal_managed_tensor
        SOURCES managed/tensor_test.c ../src/tensor.c ../../port/linux/tensor.c
        INCLUDE ../adapters ../../port/linux
        LINK xiaotai_port INCLUDE_ONLY xiaotai_hal)
    target_compile_definitions(hal_managed_tensor PRIVATE
        XIAOTAI_HAL_TENSOR=1 XT_MICRO_SLOT=0 XT_ACCELERATOR_SLOT=1)
    xiaotai_host_test(hal_managed_cover
        SOURCES managed/cover_test.c ../src/scaler.c ../../port/linux/cover_stream.c
        INCLUDE ../adapters ../../port/linux/include ../../port/linux
        LINK xiaotai_port INCLUDE_ONLY xiaotai_hal)
    target_compile_definitions(hal_managed_cover PRIVATE XIAOTAI_HAL_SCALER=1)
    xiaotai_host_test(hal_managed_streams
        SOURCES integrated_av_test.c managed/board.c ../src/hal.c
                ../src/integrated_av.c ../src/integrated_entry.c ../src/panel.c ../src/surface.c
                ../../port/linux/chip.c ../../port/linux/av_streams.c ../../port/linux/panel_stream.c
        INCLUDE managed ../adapters ../../port/linux/include
        LINK xiaotai_port INCLUDE_ONLY xiaotai_hal xiaotai_framework)
    target_compile_definitions(hal_managed_streams PRIVATE
        XIAOTAI_HAL_INTEGRATED_AV=1 XIAOTAI_HAL_AUDIO_TIMING=1 XIAOTAI_HAL_PANEL=1
        XIAOTAI_PORT_DISPLAY=1 XIAOTAI_PORT_TOUCH=1)
endif()

xiaotai_host_test(hal_coprocessor_hosted SOURCES coprocessor_hosted_test.c
                  ../adapters/coprocessor_hosted.c LINK xiaotai_hal
                  INCLUDE ../drivers/hosted/include)

xiaotai_host_test(hal_echo_canceller SOURCES echo_canceller_test.c ../adapters/echo_canceller.c
                  INCLUDE ../drivers/include LINK xiaotai_port)
xiaotai_host_test(hal_echo_canceller_contract SOURCES echo_canceller_contract.c ../adapters/echo_canceller.c
                  INCLUDE ../drivers/include LINK xiaotai_port)

xiaotai_host_test(hal_h264_encoder SOURCES h264_encoder_test.c ../adapters/h264_encoder.c
                  ../drivers/camera/src/h264_scan.c LINK xiaotai_hal)
xiaotai_enable_video_camera(hal_h264_encoder)
