# SPDX-License-Identifier: MIT
# The 3.0 basic application of the ESP-IDF boards (include/xiaotai/esp_app.h):
# app_main's flow, the boot checks and the status screen, shared by the board
# projects (firmware/esp-idf/<chip>/<board>), which keep their board table,
# sdkconfig and hooks. Built once per project: the product's generated header
# comes from that project's generated/ directory. The optional TiRTC build
# (XIAOTAI_TIRTC_DIR, set by the project) adds the backend's boot probe.
if(NOT ESP_PLATFORM)
    return()
endif()
idf_build_get_property(project_dir PROJECT_DIR)
set(tirtc)
if(XIAOTAI_TIRTC_DIR OR NOT "$ENV{XIAOTAI_TIRTC_DIR}" STREQUAL "")
    set(tirtc xiaotai_rtc_tirtc)
endif()
include("${project_dir}/generated/xiaotai_3_0.cmake")
set(app_sources src/start.c src/esp_app.c src/status_screen.c src/signaling_check.c src/media_check.c src/live_check.c src/live_ai.c)
set(adapters)
set(definitions)
if(XIAOTAI_APP_H264 OR XIAOTAI_APP_MJPEG)
    list(APPEND adapters xiaotai_hal_camera)
    list(APPEND definitions XIAOTAI_APP_VIDEO=1)
    if(XIAOTAI_APP_H264)
        list(APPEND app_sources src/video_h264.c)
        if(XIAOTAI_P4_H264_DUMP)
            list(APPEND definitions XIAOTAI_P4_H264_DUMP=1)
        endif()
    else()
        list(APPEND app_sources src/video_mjpeg.c)
    endif()
endif()
if(XIAOTAI_APP_HOSTED)
    list(APPEND definitions XIAOTAI_APP_HOSTED=1)
endif()
if(XIAOTAI_APP_USB_CDC)
    list(APPEND app_sources src/usb_console.c)
    list(APPEND adapters espressif__esp_tinyusb esp_system esp_hw_support esp_hal_wdt freertos)
    list(APPEND definitions XIAOTAI_APP_USB_CDC=1)
endif()
list(TRANSFORM app_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                       PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src" "${project_dir}/generated"
                       PRIV_REQUIRES xiaotai_port xiaotai_framework xiaotai_at xiaotai_hal xiaotai_identity xiaotai_discovery
                                     xiaotai_desk xiaotai_status_panel xiaotai_desk_console xiaotai_net xiaotai_signaling
                                     xiaotai_rtc xiaotai_media xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol
                                     xiaotai_contacts xiaotai_bridge xiaotai_api xiaotai_cloud xiaotai_discovery xiaotai_json
                                     xiaotai_hal_drivers
                                     ${tirtc} ${adapters})
if(definitions)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${definitions})
endif()
if(tirtc)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_ESP_APP_TIRTC=1)
endif()
