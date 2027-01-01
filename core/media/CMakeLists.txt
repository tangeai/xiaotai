# SPDX-License-Identifier: MIT
# Device pipeline and frame exchange. Only the event bus, device abstraction and port are needed.
set(media_sources src/g711.c src/resample.c src/bridge.c src/mjpeg.c
                  stream/prompt.c sense/speech.c src/pipeline.c src/audio.c src/video.c src/encoder.c
                  stream/jitter.c stream/plc.c stream/av_sync.c stream/alaw_framer.c)
if(ESP_PLATFORM)
    if(XT_DEVICE_LISTEN)
        list(APPEND media_sources sense/listener.c sense/capture.c sense/wake.c)
    endif()
    list(TRANSFORM media_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${media_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port PRIV_REQUIRES xiaotai_hal xiaotai_framework)
    if(XT_DEVICE_LISTEN AND NOT CMAKE_BUILD_EARLY_EXPANSION)
        include("${CMAKE_CURRENT_LIST_DIR}/sense/xiaozhi.cmake")
        xt_add_xiaozhi(${COMPONENT_LIB} "${CMAKE_SOURCE_DIR}/generated/xiaozhi_${XT_KWS_XIAOZHI}.c"
            "${XT_WAKE_PHRASE}")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XT_DEVICE_WAKE=1
            XT_SENSE_LISTENER_STACK_BYTES=${XT_SENSE_LISTENER_STACK_BYTES})
    endif()
    include("${CMAKE_CURRENT_LIST_DIR}/../../product/assets/audio/rings/embed.cmake")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${xt_ring_dir}")
    # Keep the built-ins in the image even before a product calls prompt_start.
    target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:-u,xiaotai_media_prompt_start")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_MEDIA_REQUIRE_HAL=1)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_hal xiaotai_framework)
include("${CMAKE_CURRENT_LIST_DIR}/../../product/assets/audio/rings/embed.cmake")
include_directories("${xt_ring_dir}")
add_library(xiaotai_media STATIC ${media_sources})
target_include_directories(xiaotai_media PUBLIC include)
target_link_libraries(xiaotai_media PUBLIC xiaotai_port PRIVATE xiaotai_hal xiaotai_framework)
target_compile_definitions(xiaotai_media PRIVATE XIAOTAI_MEDIA_REQUIRE_HAL=1)
target_compile_features(xiaotai_media PUBLIC c_std_11)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
