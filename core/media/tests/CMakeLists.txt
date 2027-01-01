# SPDX-License-Identifier: MIT
xiaotai_host_test(media_stream_replay SOURCES stream_replay_test.c LINK xiaotai_media INCLUDE ../stream)
xiaotai_host_test(core_media_playout SOURCES playout_test.c LINK xiaotai_media INCLUDE ../stream)
xiaotai_host_test(core_media SOURCES media_test.c control_contract.c frame_contract.c LINK xiaotai_media)
configure_file(prompt_contract.c prompt_contract.cpp COPYONLY)
xiaotai_host_test(core_media_prompt_c11 SOURCES prompt_contract.c INCLUDE ../include)
xiaotai_host_test(core_media_prompt_cpp17 SOURCES "${CMAKE_CURRENT_BINARY_DIR}/prompt_contract.cpp" INCLUDE ../include)
xiaotai_host_test(core_media_prompt_cpp20 SOURCES "${CMAKE_CURRENT_BINARY_DIR}/prompt_contract.cpp" INCLUDE ../include)
set_target_properties(core_media_prompt_c11 PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS OFF)
set_target_properties(core_media_prompt_cpp17 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS OFF)
set_target_properties(core_media_prompt_cpp20 PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS OFF)
set_property(TARGET core_media_prompt_c11 core_media_prompt_cpp17 core_media_prompt_cpp20
             APPEND PROPERTY COMPILE_OPTIONS -Wall -Wextra -Werror -pedantic-errors)

# Keep the selected analyzer outside the pipeline's private include paths.
set(analysis "${CMAKE_CURRENT_SOURCE_DIR}/../../media_plugins/companion")
add_library(test_companion_analysis OBJECT "${analysis}/analyzer.c" "${analysis}/detector.c"
                                           "${analysis}/vision_flame.c")
target_include_directories(test_companion_analysis PRIVATE ../include ../../../port/include)
target_compile_definitions(test_companion_analysis PRIVATE XT_IMAGE_MODEL_SLOT=1)
xiaotai_host_test(core_media_detector SOURCES detector_test.c ../vision/image_model.c
                  LINK test_companion_analysis xiaotai_port m INCLUDE ../include "${analysis}" INCLUDE_ONLY xiaotai_hal)
target_compile_definitions(core_media_detector PRIVATE XT_IMAGE_MODEL_SLOT=1)
xiaotai_host_test(core_media_pipeline SOURCES pipeline_test.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_inputs SOURCES inputs_test.c camera_fixture.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_encoder SOURCES encoder_test.c camera_fixture.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_jpeg SOURCES jpeg_test.c camera_fixture.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_encoder_live SOURCES encoder_test.c camera_fixture.c ../src/video.c LINK xiaotai_media xiaotai_hal xiaotai_framework)
xiaotai_host_test(core_media_jpeg_live SOURCES jpeg_test.c camera_fixture.c ../src/video.c LINK xiaotai_media xiaotai_hal xiaotai_framework)
target_compile_definitions(core_media_jpeg PRIVATE CAMERA_TEST_PLAYOUT)
target_compile_definitions(core_media_jpeg_live PRIVATE CAMERA_TEST_PLAYOUT)
foreach(target core_media_encoder_live core_media_jpeg_live)
    target_compile_definitions(${target} PRIVATE XIAOTAI_MEDIA_REQUIRE_HAL=1 XIAOTAI_MJPEG_VIEW_FPS=12)
endforeach()
foreach(target core_media_encoder core_media_encoder_live core_media_jpeg core_media_jpeg_live)
    target_compile_definitions(${target} PRIVATE CAMERA_TEST_CLOCK)
    target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_time_us LINKER:--wrap=xiaotai_delay_ms
                    LINKER:--wrap=xiaotai_signal_take)
endforeach()
xiaotai_host_test(core_media_native_h264 SOURCES native_h264_test.c LINK xiaotai_media xiaotai_hal xiaotai_framework)
if(XIAOTAI_HOST_SANITIZE)
    target_link_options(core_media_pipeline PRIVATE LINKER:--wrap=xiaotai_signal_take)
    target_compile_definitions(core_media_pipeline PRIVATE TEST_WORKER_WAKE=1)
    add_test(NAME core_media_capture_wake COMMAND core_media_pipeline capture_wake)
    add_test(NAME core_media_audio_wake COMMAND core_media_pipeline audio_wake)
    add_test(NAME core_media_video_wake COMMAND core_media_pipeline video_wake)
    set_tests_properties(core_media_capture_wake core_media_audio_wake core_media_video_wake PROPERTIES TIMEOUT 15 LABELS media)
    add_test(NAME core_media_unpaced COMMAND core_media_pipeline unpaced)
    set_tests_properties(core_media_unpaced PROPERTIES TIMEOUT 20 LABELS media)
endif()

# Exercise the production pipeline and HAL with host device implementations.
xiaotai_host_test(core_media_wire SOURCES wire_test.c camera_fixture.c
                  ../../../hal/src/video_encoder.c LINK xiaotai_media xiaotai_hal)
xiaotai_enable_video_camera(core_media_wire)
xiaotai_host_test(core_media_h264_downscale SOURCES h264_downscale_test.c
                  ../../../hal/src/video_encoder.c LINK xiaotai_media xiaotai_hal)
xiaotai_enable_video_camera(core_media_h264_downscale)
target_link_options(core_media_h264_downscale PRIVATE "LINKER:--wrap=xiaotai_mem_alloc"
                    "LINKER:--wrap=xiaotai_mem_free"
                    "LINKER:--wrap=xiaotai_mem_has_external" "LINKER:--wrap=xiaotai_time_us"
                    "LINKER:--wrap=xiaotai_hal_video_encoder_close")
xiaotai_host_test(core_media_video_decoder SOURCES video_decoder_pipeline_test.c
                  ../src/video.c ../../../hal/src/video_decoder.c
                  LINK xiaotai_media xiaotai_hal xiaotai_framework INCLUDE ../src ../../../port/esp-idf)
target_compile_definitions(core_media_video_decoder PRIVATE
                           XIAOTAI_MEDIA_REQUIRE_HAL=1 XIAOTAI_MEDIA_VIDEO_TEST=1 XIAOTAI_VIDEO_DECODER=1)
xiaotai_host_test(core_media_camera_stack SOURCES camera_stack_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_camera_stack PRIVATE "LINKER:--wrap=xiaotai_task_create"
                    "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(core_media_diagnostics SOURCES diagnostics_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_diagnostics PRIVATE "LINKER:--wrap=xiaotai_signal_take" "LINKER:--wrap=xiaotai_media_alaw_encode"
                    "LINKER:--wrap=xiaotai_mem_has_external"
                    "LINKER:--wrap=xiaotai_time_us")
xiaotai_host_test(core_media_playback_queue SOURCES playback_queue_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_playback_queue PRIVATE "LINKER:--wrap=xiaotai_mem_has_external"
                    "LINKER:--wrap=xiaotai_media_bridge_close"
                    "LINKER:--wrap=xiaotai_mem_alloc")
xiaotai_host_test(core_media_playback_rollback SOURCES playback_rollback_test.c LINK xiaotai_media xiaotai_hal xiaotai_framework)
xiaotai_host_test(core_media_loopback SOURCES loopback_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_loopback PRIVATE "LINKER:--wrap=xiaotai_mem_alloc" "LINKER:--wrap=xiaotai_mem_free")
xiaotai_host_test(core_media_aec SOURCES aec_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_aec PRIVATE LINKER:--wrap=xiaotai_task_create LINKER:--wrap=xiaotai_media_bridge_uplink
                    LINKER:--wrap=xiaotai_time_us LINKER:--wrap=xiaotai_signal_take)
if(XIAOTAI_HOST_SANITIZE)
    foreach(mode park stop epoch)
        add_test(NAME core_media_backlog_${mode} COMMAND core_media_aec ${mode})
        set_tests_properties(core_media_backlog_${mode} PROPERTIES TIMEOUT 10 LABELS media)
    endforeach()
    foreach(mode dual dual_delay quad quad_delay mono independent)
        add_test(NAME core_media_sweep_${mode} COMMAND core_media_aec sweep ${mode})
        set_tests_properties(core_media_sweep_${mode} PROPERTIES TIMEOUT 20 LABELS media)
    endforeach()
    foreach(mode warm short cold early rx filter reader)
        add_test(NAME core_media_resume_${mode} COMMAND core_media_aec ${mode} aec)
        set_tests_properties(core_media_resume_${mode} PROPERTIES TIMEOUT 20 LABELS media)
    endforeach()
    add_test(NAME core_media_capture_toggle COMMAND core_media_aec capture dual)
    set_tests_properties(core_media_capture_toggle PROPERTIES TIMEOUT 20 LABELS media)
    add_test(NAME core_media_resume_raw COMMAND core_media_aec warm raw)
    add_test(NAME core_media_resume_dual COMMAND core_media_aec warm dual)
    set_tests_properties(core_media_resume_raw core_media_resume_dual PROPERTIES TIMEOUT 20 LABELS media)
    add_test(NAME core_media_aec_bypass COMMAND core_media_aec bypass)
    add_test(NAME core_media_aec_unavailable COMMAND core_media_aec unavailable)
    add_test(NAME core_media_aec_duplex COMMAND core_media_aec duplex)
    set_tests_properties(core_media_aec_bypass core_media_aec_unavailable core_media_aec_duplex
                         PROPERTIES TIMEOUT 20 LABELS media)
endif()

# Keep the managed pipeline and its optional codecs private to the native
# fixtures. No production library inherits these sources or definitions.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    set(stream_support ../../../common/framework/src/task_scope.c
                       ../../../tests/host/terminal/standalone_scope.c)
    set(stream_includes ../../../platforms/common/include)
    set(stream_interfaces xiaotai_media xiaotai_hal xiaotai_framework)
    xiaotai_host_test(core_media_stream_queue SOURCES terminal_queue_test.c
        LINK xiaotai_port INCLUDE ${stream_includes} INCLUDE_ONLY ${stream_interfaces})
    xiaotai_host_test(core_media_sound
        SOURCES sound_test.c ../sense/listener.c ../sense/speech.c ../sense/capture.c
                ../sense/wake.c ${stream_support}
        LINK xiaotai_port m INCLUDE ${stream_includes} INCLUDE_ONLY ${stream_interfaces})
    target_link_options(core_media_sound PRIVATE "LINKER:--wrap=xiaotai_mem_calloc")

    # The pinned pair is already in product assets. No SDK or network
    # access is needed to replay failures of the optional inference engine.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(media_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(wake_input "${media_root}/product/assets/models/nihaoxiaotai/nihaoxiaotai_v9.3_voice_r2_tflite")
    set(wake_gen "${CMAKE_CURRENT_BINARY_DIR}/wake/voice-r2")
    set(wake_script "${media_root}/tools/firmware/embed-kws-model.py")
    add_custom_command(OUTPUT "${wake_gen}/xt_wake_profile.h" "${wake_gen}/head.h" "${wake_gen}/mel_filterbank.h"
        COMMAND "${Python3_EXECUTABLE}" "${wake_script}" voice-r2 "${wake_input}" "${wake_gen}"
        DEPENDS "${wake_script}" "${wake_input}/nihaoxiaotai.tflite" "${wake_input}/head.h"
                ../sense/third_party/voicute-kws/wake_profiles.json ../sense/third_party/voicute-kws/provenance.json
                "${media_root}/platforms/esp-idf/components/starter_voice/vendor/mel_filterbank.h"
        BYPRODUCTS "${wake_gen}/profile.json" "${wake_gen}/tensor_data.inc" VERBATIM)
    xiaotai_host_test(core_media_wake_model
        SOURCES wake_model_test.c ../sense/classifier.c ../sense/kws_features.c ../sense/listener.c
                ../sense/speech.c ../sense/capture.c ../sense/wake.c ${stream_support} "${wake_gen}/xt_wake_profile.h"
        LINK xiaotai_port m INCLUDE ${stream_includes} "${wake_gen}" INCLUDE_ONLY ${stream_interfaces})
    target_compile_definitions(core_media_wake_model PRIVATE XT_WAKE_MODEL=1 XT_FEATURE_MODEL_SLOT=1
        XT_WAKE_TEST_DRIVER=1)

    include(../sense/xiaozhi.cmake)
    set(synthetic "${CMAKE_CURRENT_BINARY_DIR}/synthetic.c")
    add_custom_command(OUTPUT "${synthetic}"
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/xiaozhi_fixture.py" "${synthetic}"
        DEPENDS xiaozhi_fixture.py "${media_root}/tools/firmware/fetch_xiaozhi_wake_models.py" VERBATIM)
    xiaotai_host_test(core_media_xiaozhi
        SOURCES xiaozhi_wake_test.c ../sense/listener.c ../sense/speech.c ../sense/capture.c
                ../sense/wake.c ${stream_support}
        LINK xiaotai_port m INCLUDE ${stream_includes} INCLUDE_ONLY ${stream_interfaces})
    xt_add_xiaozhi(core_media_xiaozhi "${synthetic}" "ni hao xiao tai")
    target_compile_options(core_media_xiaozhi PRIVATE "$<$<CONFIG:Release>:-DNDEBUG>")
    target_link_options(core_media_xiaozhi PRIVATE LINKER:--wrap=xiaotai_time_us LINKER:--gc-sections
        LINKER:--wrap=xiaotai_task_create)
    xiaotai_host_test(core_media_listener_off
        SOURCES listener_off_test.c ../sense/listener.c ../sense/capture.c ../sense/wake.c ${stream_support}
        LINK xiaotai_port m INCLUDE ${stream_includes} INCLUDE_ONLY ${stream_interfaces})
    target_compile_options(core_media_listener_off PRIVATE -DNDEBUG)
    target_link_options(core_media_listener_off PRIVATE LINKER:--wrap=xiaotai_task_create)
    set(device_sources ${media_sources})
    list(TRANSFORM device_sources PREPEND "../")
    xiaotai_host_test(core_media_device_wake SOURCES device_wake_test.c ${device_sources}
        ../sense/listener.c ../sense/capture.c ../sense/wake.c
        INCLUDE ../include LINK xiaotai_port xiaotai_hal xiaotai_framework m)
    target_compile_definitions(core_media_device_wake PRIVATE XIAOTAI_MEDIA_REQUIRE_HAL=1
        XT_DEVICE_WAKE=1 XT_SENSE_LISTENER_STACK_BYTES=16384)
    xt_add_xiaozhi(core_media_device_wake "${synthetic}" "ni hao xiao tai")
    target_compile_options(core_media_device_wake PRIVATE -DNDEBUG)
    target_link_options(core_media_device_wake PRIVATE LINKER:--wrap=xiaotai_task_create
        LINKER:--wrap=xiaotai_mem_has_external LINKER:--wrap=xiaotai_task_set_current_priority
        LINKER:--gc-sections)
    if(XIAOTAI_HOST_SANITIZE)
        add_test(NAME core_media_wake_conflict COMMAND "${CMAKE_C_COMPILER}" -std=c11
            -DXT_WAKE_MODEL=1 -DXT_WAKE_XIAOZHI=1 -fsyntax-only -x c
            "${CMAKE_CURRENT_SOURCE_DIR}/../sense/wake.h")
        set_tests_properties(core_media_wake_conflict PROPERTIES LABELS media
            PASS_REGULAR_EXPRESSION "Voicute and xiaozhi wake backends are mutually exclusive")
    endif()

    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(STREAM_OPUS QUIET IMPORTED_TARGET opus)
        pkg_check_modules(STREAM_JPEG QUIET IMPORTED_TARGET libjpeg)
    endif()
    if(TARGET PkgConfig::STREAM_OPUS)
        set(stream_sources ../src/pipeline.c ../src/g711.c ../src/resample.c
            ../stream/video_io.c ../stream/prompt.c ../sense/speech.c ../stream/ingress.c
            ../stream/stream.c ../stream/pcm.c ../stream/h264.c ${stream_support})
        xiaotai_host_test(core_media_stream
            SOURCES stream_test.c ${stream_sources} ../../../hal/src/hal.c
                    ../../../hal/src/integrated_av.c ../../../port/linux/chip.c
                    ../../../port/linux/av_streams.c
            LINK xiaotai_port PkgConfig::STREAM_OPUS m
            INCLUDE ${stream_includes} ../../../hal/adapters ../../../hal/tests/managed ../../../port/linux/include
            INCLUDE_ONLY ${stream_interfaces})
        target_compile_definitions(core_media_stream PRIVATE XIAOTAI_MEDIA_STREAM_IO=1
            XIAOTAI_HAL_INTEGRATED_AV=1 XIAOTAI_HAL_AUDIO_TIMING=1)
        target_link_options(core_media_stream PRIVATE "LINKER:--wrap=xiaotai_hal_audio_output")
        target_link_options(core_media_stream PRIVATE LINKER:--wrap=xiaotai_signal_take)
        target_compile_definitions(core_media_stream PRIVATE TEST_CAMERA_WAKE=1)
        target_compile_definitions(core_media_stream PRIVATE TEST_PLAYOUT_CLOCK=1)
        target_link_options(core_media_stream PRIVATE LINKER:--wrap=xiaotai_time_us)
        add_test(NAME core_media_stream_tail COMMAND core_media_stream tail)
        set_tests_properties(core_media_stream_tail PROPERTIES TIMEOUT 15 LABELS media)
        foreach(order unmute_first hangup_first)
            add_test(NAME core_media_stream_${order} COMMAND core_media_stream ${order})
            set_tests_properties(core_media_stream_${order} PROPERTIES TIMEOUT 10 LABELS media)
        endforeach()
        add_test(NAME core_media_stream_wake COMMAND core_media_stream wake)
        set_tests_properties(core_media_stream_wake PROPERTIES TIMEOUT 15 LABELS media)
        xiaotai_host_test(core_media_scene
            SOURCES vision_test.c ../../../hal/src/tensor.c ${stream_sources} ../vision/worker.c
                    ../vision/image_model.c
            LINK test_companion_analysis xiaotai_port PkgConfig::STREAM_OPUS m
            INCLUDE ${stream_includes} "${analysis}" INCLUDE_ONLY ${stream_interfaces})
        target_compile_definitions(core_media_scene PRIVATE XIAOTAI_MEDIA_STREAM_IO=1
            XIAOTAI_MEDIA_SCENE=1 XIAOTAI_MEDIA_IMAGE_ANALYSIS=1 XIAOTAI_HAL_AUDIO_TIMING=1)
        target_sources(core_media_scene PRIVATE ../../../tests/host/terminal/paired_models.c
            ../../../port/linux/tensor.c ../sense/listener.c ../sense/capture.c ../sense/wake.c
            ../sense/kws_features.c ../sense/classifier.c "${wake_gen}/xt_wake_profile.h")
        target_include_directories(core_media_scene PRIVATE ../../../tests/host/terminal
            ../../../port/linux ../../../hal/adapters "${wake_gen}")
        target_compile_definitions(core_media_scene PRIVATE XT_PAIRED_MODELS=1 XIAOTAI_HAL_TENSOR=1
            XT_MICRO_SLOT=0 XT_ACCELERATOR_SLOT=1 XT_FEATURE_MODEL_SLOT=0 XT_WAKE_MODEL=1)
        target_link_options(core_media_scene PRIVATE "LINKER:--wrap=xt_detector_open")
    else()
        message(STATUS "Media stream and scene replays require pkg-config and Opus")
    endif()
    if(TARGET PkgConfig::STREAM_JPEG)
        include(CheckCSourceCompiles)
        include(CMakePushCheckState)
        cmake_push_check_state(RESET)
        set(CMAKE_REQUIRED_LIBRARIES PkgConfig::STREAM_JPEG)
        check_c_source_compiles("#include <stdio.h>
            #include <jpeglib.h>
            int main(void) { return (int) JCS_EXT_BGRA; }" STREAM_JPEG_HAS_BGRA)
        cmake_pop_check_state()
    endif()
    if(TARGET PkgConfig::STREAM_JPEG AND STREAM_JPEG_HAS_BGRA)
        if(TARGET PkgConfig::STREAM_OPUS)
            xiaotai_host_test(core_media_joined
                SOURCES stream_test.c ${stream_sources} ../stream/canvas.c ../vision/worker.c
                        ../sense/listener.c ../sense/capture.c ../sense/wake.c
                        ../../../hal/src/video_decoder.c ../../../hal/src/hal.c ../../../hal/src/integrated_av.c
                        ../../../port/linux/chip.c ../../../port/linux/av_streams.c
                LINK xiaotai_port PkgConfig::STREAM_OPUS PkgConfig::STREAM_JPEG m
                INCLUDE ${stream_includes} ../../../hal/adapters ../../../hal/tests/managed ../../../port/linux/include
                INCLUDE_ONLY ${stream_interfaces})
            target_compile_definitions(core_media_joined PRIVATE XIAOTAI_MEDIA_STREAM_IO=1 XT_JOINED_MEDIA=1
                XIAOTAI_HAL_INTEGRATED_AV=1 XIAOTAI_HAL_AUDIO_TIMING=1 XIAOTAI_MEDIA_SCENE=1)
            target_link_options(core_media_joined PRIVATE "LINKER:--wrap=xiaotai_hal_audio_output")
        endif()
        xiaotai_host_test(core_media_canvas
            SOURCES canvas_test.c ../stream/canvas.c ../../../hal/src/video_decoder.c ${stream_support}
            LINK xiaotai_port PkgConfig::STREAM_JPEG m
            INCLUDE ${stream_includes} INCLUDE_ONLY ${stream_interfaces})
    else()
        message(STATUS "Media canvas replay requires pkg-config and libjpeg with BGRA support")
    endif()
endif()

# Recompile the device pipeline with the same opt-in as the transport.
set(ab_sources ${media_sources})
list(TRANSFORM ab_sources PREPEND "../")
add_library(test_device_media STATIC EXCLUDE_FROM_ALL ${ab_sources})
target_compile_options(test_device_media PRIVATE ${XIAOTAI_HOST_COMPILE_OPTIONS})
target_link_libraries(test_device_media PUBLIC xiaotai_port xiaotai_hal xiaotai_framework)
target_include_directories(test_device_media PUBLIC ../include)
target_compile_definitions(test_device_media PUBLIC XIAOTAI_MEDIA_REQUIRE_HAL=1 XIAOTAI_DEVICE_PLAYOUT=1)
xiaotai_host_test(core_media_device_playout SOURCES device_playout_test.c LINK test_device_media)
target_link_options(core_media_device_playout PRIVATE "LINKER:--wrap=xiaotai_mem_alloc"
                    "LINKER:--wrap=xiaotai_event_emit")

xiaotai_host_test(core_media_prompt SOURCES prompt_test.c LINK xiaotai_media xiaotai_hal xiaotai_framework)
target_link_options(core_media_prompt PRIVATE "LINKER:--wrap=xiaotai_event_emit")
xiaotai_host_test(media_stream_av_sync SOURCES av_sync_test.c LINK xiaotai_media INCLUDE ../stream)
xiaotai_host_test(media_stream_alaw SOURCES alaw_test.c LINK xiaotai_media INCLUDE ../stream)
