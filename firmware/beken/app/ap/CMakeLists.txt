# SPDX-License-Identifier: MIT
# Shared BK7258 AP entry component: links the 3.0 stack and thin L7 SDK hooks.
set(_gen_dir "${XIAOTAI_GENERATED_DIR}")
if(NOT _gen_dir AND DEFINED ENV{XIAOTAI_GENERATED_DIR})
    set(_gen_dir "$ENV{XIAOTAI_GENERATED_DIR}")
endif()

# Early dependency expansion runs outside the project variable scope.
if(NOT DEFINED XIAOTAI_UI_STACK)
    include("${_gen_dir}/xiaotai_3_0.cmake")
endif()
set(_ui_deps)
if(XIAOTAI_UI_STACK STREQUAL "lvgl")
    list(APPEND _ui_deps xiaotai_companion_ui)
endif()

armino_component_register(
    SRCS
        ../main/main.c
        atomic64.c
        beken_sdk_hooks.c
        bk_rtc_mutex_guard_core.c
        bk_rtc_mutex_guard.c
    INCLUDE_DIRS
        .
        "${_gen_dir}"
    PRIV_REQUIRES
        bk_common
        bk_rtos
        bk_vfs
        bk_wifi_driver
        bk_wifi
        bk_netif
        lwip_intf_v2_1
        easy_flash
        media_service
        multimedia
        audio_record
        audio_play
        bk_display
        bk_peripheral
        psa_mbedtls
        zlib
        xiaotai_port
        xiaotai_framework
        xiaotai_json
        xiaotai_eventlog
        xiaotai_at
        xiaotai_hal_drivers
        xiaotai_hal
        xiaotai_net
        xiaotai_discovery
        xiaotai_signaling
        xiaotai_rtc
        xiaotai_rtc_tirtc
        xiaotai_media
        xiaotai_api
        xiaotai_identity
        xiaotai_protocol
        xiaotai_contacts
        xiaotai_call
        xiaotai_ai_chat
        xiaotai_intercom
        xiaotai_desk
        xiaotai_bridge
        xiaotai_cloud
        ${_ui_deps}
        xiaotai_status_panel
        xiaotai_desk_console
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=TiRtcInit"
        "-Wl,--wrap=rtos_init_mutex"
        "-Wl,--wrap=rtos_deinit_mutex"
    )
    if(DEFINED ENV{XIAOTAI_DISCOVERY_URL} AND
       NOT "$ENV{XIAOTAI_DISCOVERY_URL}" STREQUAL "")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
            "XIAOTAI_DISCOVERY_URL=\"$ENV{XIAOTAI_DISCOVERY_URL}\"")
    endif()
endif()
