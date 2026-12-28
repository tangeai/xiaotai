# SPDX-License-Identifier: MIT
# L4 hardware abstraction: part interfaces (include/xiaotai/hal.h), the board
# as a C function table (include/xiaotai/board_ops.h) and the query layer
# (src/hal.c). Plain C11; the selected board package defines
# xiaotai_board_selected().
function(xiaotai_enable_video_camera target)
    target_compile_definitions(${target} PRIVATE XIAOTAI_VIDEO_CAMERA=1)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/drivers/camera/include"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/drivers/camera/src")
endfunction()

set(aec_dir "${CMAKE_CURRENT_LIST_DIR}/../port/esp-idf")
if(ESP_PLATFORM)
    set(hal_priv_requires xiaotai_framework)
    if(IDF_TARGET STREQUAL "esp32p4" OR IDF_TARGET STREQUAL "esp32s31")
        list(APPEND hal_priv_requires esp_driver_jpeg esp_driver_ppa esp_mm)
    endif()
    idf_component_register(SRCS "${CMAKE_CURRENT_LIST_DIR}/src/hal.c" "${CMAKE_CURRENT_LIST_DIR}/src/video_encoder.c"
                                "${CMAKE_CURRENT_LIST_DIR}/src/video_decoder.c"
                                "${CMAKE_CURRENT_LIST_DIR}/src/tensor.c"
                                "${CMAKE_CURRENT_LIST_DIR}/src/audio_aec.c"
                                "${CMAKE_CURRENT_LIST_DIR}/src/live_display.c"
                                "${CMAKE_CURRENT_LIST_DIR}/adapters/ota_writer.c"
                                "${CMAKE_CURRENT_LIST_DIR}/adapters/ota_observer.c"
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port
                           PRIV_REQUIRES ${hal_priv_requires})
    idf_build_get_property(parts BUILD_COMPONENTS)
    if("espressif__esp-sr" IN_LIST parts)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_AUDIO_AEC=1)
        target_sources(${COMPONENT_LIB} PRIVATE "${aec_dir}/audio_aec_sr.c")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${aec_dir}")
        idf_component_get_property(sr_lib "espressif__esp-sr" COMPONENT_LIB)
        target_link_libraries(${COMPONENT_LIB} PRIVATE ${sr_lib})
    endif()
    if(CONFIG_SOC_JPEG_DECODE_SUPPORTED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_VIDEO_DECODER=1)
        target_sources(${COMPONENT_LIB} PRIVATE "${aec_dir}/video_decoder_jpeg.c")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${aec_dir}")
        target_link_options(${COMPONENT_LIB} INTERFACE
                            "LINKER:-u,xiaotai_hal_video_decoder_query"
                            "LINKER:-u,xiaotai_hal_video_decoder_prewarm"
                            "LINKER:-u,xiaotai_hal_video_decoder_open"
                            "LINKER:-u,xiaotai_hal_video_decoder_decode"
                            "LINKER:-u,xiaotai_hal_video_decoder_release"
                            "LINKER:-u,xiaotai_hal_video_decoder_close")
    endif()
    if(CONFIG_SOC_JPEG_ENCODE_SUPPORTED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_VIDEO_ENCODER_JPEG_HW=1)
        target_sources(${COMPONENT_LIB} PRIVATE "${aec_dir}/video_encoder_jpeg.c")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${aec_dir}")
        target_link_options(${COMPONENT_LIB} INTERFACE
                            "LINKER:-u,xiaotai_hal_video_encoder_query"
                            "LINKER:-u,xiaotai_hal_video_encoder_open"
                            "LINKER:-u,xiaotai_hal_video_encoder_encode"
                            "LINKER:-u,xiaotai_hal_video_encoder_release"
                            "LINKER:-u,xiaotai_hal_video_encoder_close")
    endif()
    if(CONFIG_SOC_PPA_SUPPORTED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_VIDEO_PPA=1)
        target_sources(${COMPONENT_LIB} PRIVATE "${aec_dir}/ppa_idf.c")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${aec_dir}")
    endif()
    if("xiaotai_hal_camera" IN_LIST parts)
        xiaotai_enable_video_camera(${COMPONENT_LIB})
        target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/adapters/jpeg_encoder.c")
    endif()
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework)
add_library(xiaotai_hal STATIC src/hal.c src/video_encoder.c src/video_decoder.c src/tensor.c src/audio_aec.c
            src/live_display.c adapters/ota_writer.c adapters/ota_observer.c)
target_include_directories(xiaotai_hal PUBLIC include)
target_link_libraries(xiaotai_hal PUBLIC xiaotai_port PRIVATE xiaotai_framework)
if(XIAOTAI_HOST_TESTS)
    target_compile_definitions(xiaotai_hal PRIVATE XIAOTAI_HAL_LIVE_TEST=1)
    add_subdirectory(tests)
    add_subdirectory(drivers)
    add_subdirectory(beken/tests)
endif()
