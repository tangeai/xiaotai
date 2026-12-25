# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)
project(xiaotai_embedded_linux C)
if(NOT DEFINED XT_GENERATED OR NOT EXISTS "${XT_GENERATED}/xiaotai_board_gen.h")
    message(FATAL_ERROR "Generate the board and product first with tools/build_linux.py")
endif()
include("${XT_GENERATED}/xiaotai_3_0.cmake")
if(NOT XIAOTAI_BOARD_PLATFORM STREQUAL "linux")
    message(FATAL_ERROR "Expected an embedded Linux board manifest")
endif()

# Keep terminal assembly here. The selected platform provides only the
# toolchain settings, dependencies, supervisor and peripheral targets.
get_filename_component(XT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(UI "${XT_ROOT}/app/status_panel/companion")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_C_FLAGS_RELEASE "-O2 -g -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -g -DNDEBUG")
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib")
set_property(GLOBAL PROPERTY JOB_POOLS large_source=1)

function(xt_module name)
    set(all_sources)
    foreach(file IN LISTS ARGN)
        if(IS_ABSOLUTE "${file}")
            list(APPEND all_sources "${file}")
        else()
            list(APPEND all_sources "${XT_ROOT}/${file}")
        endif()
    endforeach()
    add_library(${name} STATIC ${all_sources})
    target_compile_options(${name} PRIVATE -Wall -Wextra -Werror=implicit-function-declaration)
    target_include_directories(${name} PRIVATE "${XT_GENERATED}" "${XT_ROOT}/port/include" "${XT_ROOT}/port/linux/include")
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/../../port/linux/${XIAOTAI_BOARD_TARGET}/target.cmake")

file(GLOB_RECURSE lv_src CONFIGURE_DEPENDS "${LVGL}/src/*.c")
add_library(xt_lvgl STATIC ${lv_src})
target_include_directories(xt_lvgl PUBLIC "${LVGL}" "${UI}/config" "${XT_ROOT}/common/framework/include")
target_compile_definitions(xt_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
set(font_dir "${CMAKE_CURRENT_BINARY_DIR}/fonts")
set(font_sources)
foreach(size 24 28 36 clock_112 caption_28)
    list(APPEND font_sources "${font_dir}/ui_font_${size}.c")
endforeach()
add_custom_command(OUTPUT ${font_sources} "${font_dir}/wechat_qr.h"
    COMMAND "${Python3_EXECUTABLE}" "${UI}/tools/assets.py" "${font_dir}"
    DEPENDS "${UI}/tools/assets.py" "${UI}/tools/caption_font.py" "${UI}/assets/characters.txt"
            "${UI}/assets/fonts/manifest.json" "${UI}/assets/fonts/generated.json" "${UI}/assets/wx_xiaotai.png"
    VERBATIM)
add_library(xt_fonts STATIC ${font_sources} "${font_dir}/wechat_qr.h")
target_include_directories(xt_fonts PRIVATE "${UI}/src")
target_link_libraries(xt_fonts PUBLIC xt_lvgl)
set_target_properties(xt_fonts PROPERTIES JOB_POOL_COMPILE large_source)
xt_module(xt_ui app/status_panel/companion/src/entry.c app/status_panel/companion/src/console.c app/status_panel/companion/src/app_ui.c
    app/status_panel/companion/src/ui_caption.c app/status_panel/companion/src/ui_expression.c app/status_panel/companion/src/ui_platform.c)
target_include_directories(xt_ui PRIVATE "${XT_ROOT}/app/status_panel/src" "${font_dir}" "${XT_ROOT}/common/json/include" "${UI}/src"
    "${XT_ROOT}/common/framework/include")
add_dependencies(xt_ui xt_fonts)
target_link_libraries(xt_ui PUBLIC xt_fonts)

xt_module(xt_common
    common/at/src/at_console.c common/at/src/at_diag.c common/at/src/at_framework.c
    common/at/src/at_guarded_force.c common/at/src/at_guarded_intent.c common/at/src/at_guarded_restart.c
    common/at/src/at_guarded_set.c common/at/src/at_local.c common/at/src/at_log.c
    common/at/src/at_notify.c common/at/src/at_plain.c common/at/src/at_platform_source.c
    common/at/src/at_reply.c common/at/src/at_stream.c common/at/src/at_text.c common/at/src/at_verbs.c
    common/eventlog/src/engine.c common/eventlog/src/events.c common/eventlog/src/reader.c
    common/eventlog/src/topics.c
    common/framework/src/surface_buffer.c common/framework/src/framework.c common/framework/src/settings.c common/framework/src/commands.c
    common/json/src/json_parse.c common/json/src/json_query.c common/json/src/json_write.c)
target_include_directories(xt_common PUBLIC "${XT_ROOT}/common/at/include" "${XT_ROOT}/common/eventlog/include"
    "${XT_ROOT}/common/framework/include" "${XT_ROOT}/common/json/include"
    PRIVATE "${XT_ROOT}/common/framework/internal")

xt_module(xt_hal hal/src/integrated_entry.c hal/src/hal.c hal/src/surface.c hal/src/inference.c hal/src/integrated_av.c hal/src/panel.c hal/src/scaler.c
    "${XT_GENERATED}/xiaotai_board_gen.c")
# Integrated peripherals are optional. The portable HAL keeps the same
# minimum port contract on boards without these devices.
target_compile_definitions(xt_hal PRIVATE
    XIAOTAI_HAL_INTEGRATED_AV=1 XIAOTAI_HAL_PANEL=1
    XIAOTAI_HAL_INFERENCE=1 XIAOTAI_HAL_SCALER=1)
target_include_directories(xt_hal PRIVATE "${XT_ROOT}/common/framework/include" PUBLIC "${XT_ROOT}/hal/include")

xt_module(xt_rtc net/rtc/tirtc/src/rtc_tirtc.c net/rtc/src/rtc_session.c)
target_include_directories(xt_rtc PUBLIC "${XT_ROOT}/net/rtc/include" "${XT_ROOT}/net/rtc/tirtc/include"
    PRIVATE "${TIRTC}/include")
target_compile_definitions(xt_rtc PRIVATE XIAOTAI_RTC_EXTENDED_SDK=1)

xt_module(xt_media core/media/sense/listener.c core/media/sense/speech.c core/media/sense/capture.c
    core/media/sense/wake.c core/media/vision/worker.c core/media/vision/vision_flame.c core/media/vision/vision_rules.c
    core/media/src/g711.c core/media/src/resample.c core/media/src/mjpeg.c
    core/media/stream/ingress.c core/media/stream/canvas.c core/media/stream/stream.c core/media/stream/pcm.c core/media/stream/h264.c)
target_include_directories(xt_media PUBLIC "${XT_ROOT}/common/framework/include" "${XT_ROOT}/core/media/include" PRIVATE "${DEPS}/include")
target_include_directories(xt_media PRIVATE "${DEPS}/include/opus" "${XT_ROOT}/platforms/common/include")
target_link_libraries(xt_media PRIVATE xt_hal)

# The native station service owns credentials. 3.0 net owns driver tokens,
# retry, address generations and the event stream. No AP or UART provisioning.
xt_module(xt_net
    net/linux/managed.c net/linux/udp.c net/linux/probe.c
    net/src/backoff.c net/src/companion_at.c net/src/config.c net/src/coprocessor.c net/src/diagnostics.c
    net/src/dns_fallback.c net/src/drivers.c net/src/history.c net/src/link.c net/src/maintenance.c
    net/src/net.c net/src/probe.c net/src/provision.c net/src/scan.c net/src/serial.c
    net/src/serial_forget.c net/src/state.c net/src/store.c net/src/trace.c net/src/trace_at.c
    net/src/wifi_policy.c
    net/api/src/api.c net/api/src/api_http.c net/discovery/src/discovery.c
    net/discovery/src/endpoint_url.c net/api/async/runtime.c net/api/async/connectivity.c net/api/async/cloud.c net/api/async/channel.c
    net/api/async/service_actions.c net/api/async/service_profile.c
    net/api/async/access_store.c net/api/async/binding.c net/api/async/service_session.c
    net/api/async/analysis.c net/api/async/analysis_parse.c
    net/api/async/protocol.c net/api/async/wire.c net/api/async/link.c)
target_compile_definitions(xt_net PUBLIC CONFIG_XIAOTAI_NET_PROVISION_PORTAL=0
    CONFIG_XIAOTAI_NET_PROVISION_SERIAL=0 CONFIG_XIAOTAI_NET_WORKER_STACK_BYTES=262144)
target_include_directories(xt_net PUBLIC "${XT_ROOT}/net/api/include"
    PRIVATE "${XT_ROOT}/core/media/include" "${XT_ROOT}/net/include" "${XT_ROOT}/net/api/async"
    "${XT_ROOT}/net/src" "${XT_ROOT}/net/discovery/include" "${DEPS}/include")
target_link_libraries(xt_net PRIVATE xt_rtc xt_common xt_hal)

xt_module(xt_core core/cloud/assembly/live_start.c core/desk/companion/assembly.c core/desk/companion/entry.c core/identity/src/identity.c core/identity/src/identity_jobs.c
    core/identity/src/identity_layout.c core/identity/src/fingerprint.c core/identity/src/preferences.c
    core/identity/src/preferences_record.c core/identity/src/setting_store.c core/desk/companion/model.c
    core/desk/companion/intents.c core/desk/companion/ui_state.c core/desk/companion/ui_contract.c core/desk/companion/provisioning.c
    core/cloud/src/first_bind.c core/desk/companion/approval.c
    core/desk/companion/access.c core/desk/companion/leases.c core/desk/companion/session.c core/desk/companion/invitations.c
    core/desk/companion/monitor.c core/desk/companion/recognition.c
    core/desk/companion/vision_alarm.c core/desk/companion/room.c core/desk/companion/conversation.c core/desk/companion/preferences.c)
option(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM "Require device-side approval of a valid cloud grant" OFF)
if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
    target_compile_definitions(xt_core PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
endif()
target_compile_definitions(xt_core PRIVATE XIAOTAI_LIVE_POLL=1)
target_include_directories(xt_core PRIVATE "${XT_ROOT}/core/desk/companion" "${XT_ROOT}/core/desk/src" "${XT_ROOT}/core/desk/include" "${XT_ROOT}/core/identity/include" "${XT_ROOT}/core/identity/src" "${XT_ROOT}/core/cloud/src")
target_link_libraries(xt_core PUBLIC xt_common xt_media PRIVATE xt_net)

add_executable(${XT_LINUX_PROGRAM} "${XT_ROOT}/firmware/linux/main.c")
add_dependencies(${XT_LINUX_PROGRAM} xt_peripherals)
target_compile_options(${XT_LINUX_PROGRAM} PRIVATE -Wall -Wextra -Werror)
target_include_directories(${XT_LINUX_PROGRAM} PRIVATE "${XT_ROOT}/port/include")
target_link_directories(${XT_LINUX_PROGRAM} PRIVATE "${DEPS}/lib" "${MEDIA}/lib")
target_link_options(${XT_LINUX_PROGRAM} PRIVATE "-Wl,-rpath-link,${DEPS}/lib" "-Wl,-rpath-link,${MEDIA}/lib")
target_link_libraries(${XT_LINUX_PROGRAM} PRIVATE -Wl,--start-group
    xt_ui xt_core xt_media xt_common xt_hal xt_net xt_rtc xt_platform xt_device xt_fonts xt_lvgl
    "${TIRTC}/lib/libTiRTC.a" -Wl,--end-group
    cjson mosquitto curl ssl crypto opus jpeg atomic dl rt m pthread)

if(XT_KWS)
    add_dependencies(xt_media xt_wake_assets)
    target_compile_definitions(xt_hal PRIVATE XIAOTAI_HAL_WAKE_INFERENCE=1)
    target_sources(xt_hal PRIVATE "${XT_ROOT}/hal/src/wake_inference.c")
    target_sources(xt_media PRIVATE "${XT_ROOT}/core/media/sense/kws_features.c")
    target_include_directories(xt_media PRIVATE "${wake_dir}")
    target_compile_definitions(xt_media PUBLIC XT_WAKE_MODEL=1)
    target_link_libraries(${XT_LINUX_PROGRAM} PRIVATE xt_wake "${tflm}" m)
    set_property(TARGET ${XT_LINUX_PROGRAM} PROPERTY LINKER_LANGUAGE CXX)
    target_link_options(${XT_LINUX_PROGRAM} PRIVATE -static-libstdc++ -static-libgcc)
endif()

add_custom_target(xt_receipt ALL
    COMMAND "${Python3_EXECUTABLE}" "${BSP}/tools/receipt.py"
        "${CMAKE_BINARY_DIR}" "${XT_GENERATED}" "${XT_LABEL}"
        "$<BOOL:${XT_KWS}>" "$<BOOL:${XT_RKNN}>" "$<BOOL:${XT_RGA}>"
        "${KWS_RUNTIME}/build-manifest.txt"
    DEPENDS ${XT_LINUX_PROGRAM} xt_peripherals tirtc-supervisor
    BYPRODUCTS "${CMAKE_BINARY_DIR}/features.json" VERBATIM)

# Public surface/pointer replay using the same LVGL and fonts as the device.
add_executable(xt_panel_replay EXCLUDE_FROM_ALL "${XT_ROOT}/tests/host/terminal/panel_replay.c")
target_include_directories(xt_panel_replay PRIVATE "${XT_ROOT}/port/linux/include" "${XT_GENERATED}" "${UI}/src" "${XT_ROOT}/common/framework/include"
    "${XT_ROOT}/port/include")
target_compile_options(xt_panel_replay PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(xt_panel_replay PRIVATE xt_ui xt_common xt_platform m pthread atomic)

# Standalone integration tests. They reuse the exact release archives and ABI.
# None is a dependency of the program, the default build or the package.
add_custom_target(xt_arm_tests)
function(xt_arm_test name source)
    set(target "xt_test_${name}")
    add_executable(${target} EXCLUDE_FROM_ALL "${XT_ROOT}/${source}")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    target_include_directories(${target} PRIVATE
        "${XT_ROOT}/port/include" "${XT_ROOT}/port/linux/include"
        "${XT_ROOT}/net/api/async"
        "${XT_ROOT}/net/discovery/include" "${XT_GENERATED}" "${DEPS}/include")
    target_link_directories(${target} PRIVATE "${DEPS}/lib")
    target_link_libraries(${target} PRIVATE -Wl,--start-group xt_common xt_hal xt_net xt_media xt_platform
        xt_device -Wl,--end-group cjson mosquitto curl ssl crypto opus jpeg atomic dl rt m pthread)
    if(XT_KWS)
        target_link_libraries(${target} PRIVATE xt_wake "${tflm}" m)
        set_property(TARGET ${target} PROPERTY LINKER_LANGUAGE CXX)
        target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    add_dependencies(xt_arm_tests ${target})
endfunction()
xt_arm_test(device port/linux/tests/device_test.c)
target_include_directories(xt_test_device PRIVATE "${XT_ROOT}/port/linux")
xt_arm_test(tasks port/linux/tests/task_lifetime_test.c)
xt_arm_test(access net/api/tests/async/access_store_test.c)
xt_arm_test(link net/api/tests/async/link_test.c)
target_include_directories(xt_test_link PRIVATE "${XT_ROOT}/net/rtc/include")
xt_arm_test(protocol net/api/tests/async/protocol_test.c)
xt_arm_test(transport port/linux/tests/transport_test.c)
xt_arm_test(mqtt_cycles port/linux/tests/mqtt_lifecycle_test.c)
target_link_options(xt_test_mqtt_cycles PRIVATE -Wl,--wrap=mosquitto_loop_write -Wl,--wrap=mosquitto_connect -Wl,--wrap=mosquitto_subscribe_multiple)
target_link_options(xt_test_transport PRIVATE -Wl,--wrap=curl_slist_append -Wl,--wrap=curl_slist_free_all -Wl,--wrap=free)
xt_arm_test(binding net/api/tests/async/binding_test.c)
target_link_options(xt_test_binding PRIVATE -Wl,--wrap=xiaotai_mem_calloc)
xt_arm_test(cloud net/api/tests/async/cloud_test.c)
xt_arm_test(integrated_av hal/tests/integrated_av_test.c)
xt_arm_test(stream core/media/tests/stream_test.c)
xt_arm_test(canvas core/media/tests/canvas_test.c)
xt_arm_test(local port/linux/tests/local_test.c)
xt_arm_test(media_lease port/linux/tests/media_lease_test.c)
target_sources(xt_test_media_lease PRIVATE "${BSP}/media_lease.c")
xt_arm_test(kv port/linux/tests/kv_file_test.c)
target_include_directories(xt_test_kv PRIVATE "${XT_ROOT}/port/common")
if(XT_KWS)
    xt_arm_test(wake core/media/tests/wake_model_test.c)
    add_dependencies(xt_test_wake xt_wake_assets)
    target_include_directories(xt_test_wake PRIVATE "${wake_dir}")
endif()
