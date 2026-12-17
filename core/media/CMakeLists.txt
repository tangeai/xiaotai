# SPDX-License-Identifier: MIT
# Media (L2, include/xiaotai/media.h): G.711 A-law, the 2:1 converters and the
# bridge between 16 kHz board PCM and 8 kHz PCMA network frames; the MJPEG
# video frame check (include/xiaotai/mjpeg.h). Plain C11 on
# the port's error codes; no RTOS, vendor or RTC header.
set(media_sources src/g711.c src/resample.c src/bridge.c src/mjpeg.c)
if(ESP_PLATFORM)
    list(TRANSFORM media_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${media_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_port)
add_library(xiaotai_media STATIC ${media_sources})
target_include_directories(xiaotai_media PUBLIC include)
target_link_libraries(xiaotai_media PUBLIC xiaotai_port)
target_compile_features(xiaotai_media PUBLIC c_std_11)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
