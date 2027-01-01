# SPDX-License-Identifier: MIT
# The device's HTTP business API (L3, include/xiaotai/api.h): login, device
# profile, contacts, binding report and grant over a transport the caller
# picks, the port's HTTP client (src/api_http.c) or a local loopback server
# that checks requests as the service does (src/api_loopback.c). Plain C11 on
# the port and the common JSON library; bases come from service discovery.
set(api_sources src/cloud_ai_wire.c src/cloud_protocol.c src/cloud_contacts.c
    src/api.c src/api_loopback.c src/api_http.c src/cloud_ota.c
    src/cloud_service.c src/cloud_requests.c src/cloud_binding.c src/cloud_hw_ctrl.c src/cloud_rtc.c
    src/cloud_rtc_control.c src/cloud_rtc_notifications.c
    src/cloud_notices.c src/cloud_voip.c
    src/cloud_rtc_bridge.c src/live_pump.c)
if(XIAOTAI_CLOUD_OTA)
    list(APPEND api_sources src/cloud_ota_offer.c src/cloud_ota_http.c)
endif()
function(cloud_feature_options target)
    foreach(feature CALL WECHAT AI_TALK ROOM VIDEO_CALL LIVE_VIEW)
        if(NOT DEFINED XIAOTAI_FEATURE_${feature})
            set(XIAOTAI_FEATURE_${feature} 1)
        endif()
        target_compile_definitions(${target} PRIVATE
            XIAOTAI_FEATURE_${feature}=$<BOOL:${XIAOTAI_FEATURE_${feature}}>)
    endforeach()
endfunction()

function(cloud_ota_options target)
    if(XIAOTAI_CLOUD_OTA)
        target_compile_definitions(${target} PRIVATE XIAOTAI_CLOUD_OTA=1
            XIAOTAI_OTA_DEVICE_ORIGIN="${XIAOTAI_OTA_DEVICE_ORIGIN}")
    endif()
endfunction()
if(ESP_PLATFORM)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        idf_build_get_property(components BUILD_COMPONENTS)
        if(NOT "xiaotai_net" IN_LIST components)
            list(APPEND api_sources src/net_link_stub.c)
            set(XIAOTAI_API_WITHOUT_NET ON)
        endif()
    endif()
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
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_RTC_SEPARATE_BRIDGE=1)
    if(XIAOTAI_API_WITHOUT_NET)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_API_WITHOUT_NET=1)
    endif()
    cloud_feature_options(${COMPONENT_LIB})
    cloud_ota_options(${COMPONENT_LIB})
    if(rtc_backend)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_CLOUD_TIRTC=1)
    endif()
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_json xiaotai_discovery xiaotai_signaling xiaotai_media)
add_library(xiaotai_api STATIC ${api_sources})
target_compile_definitions(xiaotai_api PRIVATE XIAOTAI_RTC_SEPARATE_BRIDGE=1)
cloud_feature_options(xiaotai_api)
cloud_ota_options(xiaotai_api)
if(XIAOTAI_API_WITHOUT_NET)
    target_sources(xiaotai_api PRIVATE src/net_link_stub.c)
    target_compile_definitions(xiaotai_api PRIVATE XIAOTAI_API_WITHOUT_NET=1)
else()
    xiaotai_host_require(xiaotai_net)
    target_link_libraries(xiaotai_api PRIVATE xiaotai_net)
endif()
target_include_directories(xiaotai_api PUBLIC include PRIVATE ../rtc/include ../../core/media/include)
target_link_libraries(xiaotai_api PUBLIC xiaotai_port xiaotai_json xiaotai_discovery xiaotai_signaling
                      PRIVATE xiaotai_media)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
