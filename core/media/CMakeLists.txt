# SPDX-License-Identifier: MIT
# Device pipeline and frame exchange. Only the event bus, device abstraction and port are needed.
set(media_sources src/g711.c src/resample.c src/bridge.c src/mjpeg.c
                  src/pipeline.c src/audio.c src/video.c src/encoder.c)
if(ESP_PLATFORM)
    list(TRANSFORM media_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${media_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           "${CMAKE_CURRENT_LIST_DIR}/../../common/contract/include"
                           REQUIRES xiaotai_port PRIV_REQUIRES xiaotai_hal xiaotai_framework)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_MEDIA_REQUIRE_HAL=1)
    return()
endif()

xiaotai_host_require(xiaotai_views xiaotai_port xiaotai_hal xiaotai_framework)
add_library(xiaotai_media STATIC ${media_sources})
target_include_directories(xiaotai_media PUBLIC include)
target_link_libraries(xiaotai_media PUBLIC xiaotai_port xiaotai_views PRIVATE xiaotai_hal xiaotai_framework)
target_compile_definitions(xiaotai_media PRIVATE XIAOTAI_MEDIA_REQUIRE_HAL=1)
target_compile_features(xiaotai_media PUBLIC c_std_11)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
