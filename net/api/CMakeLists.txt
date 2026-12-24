# SPDX-License-Identifier: MIT
# The device's HTTP business API (L3, include/xiaotai/api.h): login, device
# profile, contacts, binding report and grant over a transport the caller
# picks, the port's HTTP client (src/api_http.c) or a local loopback server
# that checks requests as the service does (src/api_loopback.c). Plain C11 on
# the port and the common JSON library; bases come from service discovery.
set(api_sources src/api.c src/api_call.c src/api_loopback.c src/api_http.c
    src/cloud_service.c src/cloud_requests.c src/cloud_binding.c src/cloud_rtc.c src/live_pump.c)
if(ESP_PLATFORM)
    list(TRANSFORM api_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    set(rtc_backend)
    if(XIAOTAI_TIRTC_DIR OR NOT "$ENV{XIAOTAI_TIRTC_DIR}" STREQUAL "")
        set(rtc_backend xiaotai_rtc_tirtc)
    endif()
    idf_component_register(SRCS ${api_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port xiaotai_json xiaotai_discovery xiaotai_signaling
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/../rtc/include"
                                             "${CMAKE_CURRENT_LIST_DIR}/../../core/media/include"
                           PRIV_REQUIRES xiaotai_media ${rtc_backend})
    if(rtc_backend)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_CLOUD_TIRTC=1)
    endif()
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_json xiaotai_discovery xiaotai_signaling xiaotai_media)
add_library(xiaotai_api STATIC ${api_sources})
target_include_directories(xiaotai_api PUBLIC include PRIVATE ../rtc/include ../../core/media/include)
target_link_libraries(xiaotai_api PUBLIC xiaotai_port xiaotai_json xiaotai_discovery xiaotai_signaling
                      PRIVATE xiaotai_media)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
