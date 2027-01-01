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
get_filename_component(XT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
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

# Immutable slot numbers for the selected media assembly.
set(XT_FEATURE_MODEL_SLOT 0)
set(XT_IMAGE_MODEL_SLOT 1)
option(XT_KWS "Include a verified local wake model and its classifier" OFF)
set(XT_KWS_XIAOZHI "OFF" CACHE STRING "XZWK model tier (OFF, tiny, small)")
if(NOT XT_KWS_XIAOZHI MATCHES "^(OFF|tiny|small)$")
    message(FATAL_ERROR "XT_KWS_XIAOZHI must be OFF, tiny or small")
endif()
if(XT_KWS AND XT_KWS_XIAOZHI)
    message(FATAL_ERROR "XT_KWS and XT_KWS_XIAOZHI are mutually exclusive")
endif()
include("${XT_ROOT}/port/linux/${XIAOTAI_BOARD_TARGET}/target.cmake")

if(XT_KWS)
    enable_language(CXX)
    set(KWS_RUNTIME "${BSP}/.deps/kws-runtime" CACHE PATH "Verified TFLM build")
    set(KWS_INPUT "${BSP}/.deps/kws-input" CACHE PATH "Paired model and classifier directory")
    set(XT_WAKE_PROFILE "legacy" CACHE STRING "Pinned model pair")
    set(tflm "${KWS_RUNTIME}/lib/libtensorflow-microlite.a")
    file(SHA256 "${tflm}" tflm_sha)
    file(STRINGS "${KWS_RUNTIME}/build-manifest.txt" approved REGEX "^library_sha256=${tflm_sha}$")
    if(NOT approved)
        message(FATAL_ERROR "TFLM library does not match build-manifest.txt")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${KWS_RUNTIME}/build-manifest.txt" "${tflm}")
    set(wake_dir "${XT_GENERATED}/wake")
    # Verify both files on every build, including when reusing an existing cache.
    add_custom_target(xt_wake_assets
        COMMAND "${Python3_EXECUTABLE}" "${XT_ROOT}/tools/firmware/embed-kws-model.py"
            "${XT_WAKE_PROFILE}" "${KWS_INPUT}" "${wake_dir}"
        BYPRODUCTS "${wake_dir}/tensor_data.inc" "${wake_dir}/head.h"
            "${wake_dir}/mel_filterbank.h" "${wake_dir}/xt_wake_profile.h" "${wake_dir}/profile.json" VERBATIM)
    target_compile_definitions(xt_platform PRIVATE XT_MICRO_SLOT=${XT_FEATURE_MODEL_SLOT})
    add_library(xt_wake STATIC "${XT_ROOT}/port/linux/tensor_micro.cpp")
    add_dependencies(xt_wake xt_wake_assets)
    target_compile_features(xt_wake PRIVATE cxx_std_17)
    target_compile_options(xt_wake PRIVATE -fno-exceptions -fno-rtti -fno-threadsafe-statics)
    target_include_directories(xt_wake PRIVATE "${XT_ROOT}/port/include" "${wake_dir}")
    target_include_directories(xt_wake SYSTEM PRIVATE "${KWS_RUNTIME}/include")
    target_compile_definitions(xt_wake PRIVATE TFLM_REMOVE_VIRTUAL_DELETE TF_LITE_DISABLE_X86_NEON
        FLATBUFFERS_LOCALE_INDEPENDENT=0 FLATBUFFERS_PREFER_PRINTF=1)
endif()

xt_module(xt_common
    common/at/src/at_console.c common/at/src/at_diag.c common/at/src/at_framework.c
    common/at/src/at_guarded_force.c common/at/src/at_guarded_intent.c common/at/src/at_guarded_restart.c
    common/at/src/at_guarded_set.c common/at/src/at_local.c common/at/src/at_log.c
    common/at/src/at_notify.c common/at/src/at_plain.c common/at/src/at_platform_source.c
    common/at/src/at_reply.c common/at/src/at_stream.c common/at/src/at_text.c common/at/src/at_verbs.c
    common/eventlog/src/engine.c common/eventlog/src/events.c common/eventlog/src/reader.c
    common/eventlog/src/topics.c
    common/framework/src/framework.c common/framework/src/task_scope.c common/framework/src/settings.c common/framework/src/commands.c
    common/json/src/json_parse.c common/json/src/json_query.c common/json/src/json_write.c)
target_include_directories(xt_common PUBLIC "${XT_ROOT}/common/at/include" "${XT_ROOT}/common/eventlog/include"
    "${XT_ROOT}/common/framework/include" "${XT_ROOT}/common/json/include"
    PRIVATE "${XT_ROOT}/common/framework/internal")

# Use the same pinned LVGL configuration, page sources and checked-in
# glyphs as the foreground replay. Each component owns its private roots.
set(XIAOTAI_TERMINAL ON)
file(GLOB_RECURSE lv_src CONFIGURE_DEPENDS "${LVGL}/src/*.c")
add_library(xt_lvgl STATIC ${lv_src})
target_include_directories(xt_lvgl PUBLIC "${LVGL}")
add_library(xt_ui_base INTERFACE)
target_compile_definitions(xt_ui_base INTERFACE CONFIG_XIAOTAI_UI_LVGL=1 XIAOTAI_UI_HOST_PREVIEW=0)
target_include_directories(xt_ui_base INTERFACE
    "${XT_ROOT}/app/status_panel/include" "${XT_ROOT}/app/ui_themes/lcd480/include")
target_link_libraries(xt_ui_base INTERFACE xt_lvgl xt_common)
add_executable(xt_panel_replay EXCLUDE_FROM_ALL "${XT_ROOT}/tests/host/terminal/square_replay.c")
add_subdirectory("${XT_ROOT}/app/ui_core" ui_core)
add_subdirectory("${XT_ROOT}/app/ui_themes/lcd_kit" lcd_kit)
# main and the foreground loop form the Linux launcher. Keep its hook
# record private to the executable.
add_executable(${XT_LINUX_PROGRAM} "${XT_ROOT}/firmware/linux/app/main.c")
add_subdirectory("${XT_ROOT}/app/companion_ui" companion_ui)
xt_module(xt_ui app/ui_themes/lcd480/src/theme_lcd480.c app/ui_themes/lcd480/src/lcd480_background.c
    app/desk_console/assembly/live_console_app.c app/desk_console/src/live_commands.c)
target_include_directories(xt_ui PRIVATE "${XT_ROOT}/app/desk_console/include" "${XT_ROOT}/app/desk_console/src")
target_link_libraries(xt_ui PRIVATE xt_ui_core xt_lcd_kit)
target_include_directories(xt_panel_replay PRIVATE "${XT_ROOT}/port/linux/include"
    "${XT_ROOT}/port/include" "${XT_ROOT}/app/ui_core/include")
target_compile_options(xt_panel_replay PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(xt_panel_replay PRIVATE -Wl,--start-group xt_ui xt_companion xt_lcd_kit xt_ui_core xt_ui_base xt_common xt_platform xt_lvgl
    -Wl,--end-group m pthread atomic)

xt_module(xt_hal hal/src/integrated_entry.c hal/src/hal.c hal/src/surface.c hal/src/tensor.c hal/src/integrated_av.c hal/src/panel.c hal/src/scaler.c
    "${XT_GENERATED}/xiaotai_board_gen.c")
# Integrated peripherals are optional. The portable HAL keeps the same
# minimum port contract on boards without these devices.
target_compile_definitions(xt_hal PRIVATE XIAOTAI_HAL_AUDIO_TIMING=1
    XIAOTAI_HAL_INTEGRATED_AV=1 XIAOTAI_HAL_PANEL=1
    XIAOTAI_HAL_TENSOR=1 XIAOTAI_HAL_SCALER=1)
target_include_directories(xt_hal PRIVATE "${XT_ROOT}/hal/adapters" "${XT_ROOT}/common/framework/include" PUBLIC "${XT_ROOT}/hal/include")

xt_module(xt_rtc net/rtc/tirtc/src/rtc_tirtc.c
    net/rtc/tirtc/src/rtc_tirtc_callbacks.c net/rtc/src/rtc_session.c)
target_include_directories(xt_rtc PUBLIC "${XT_ROOT}/net/rtc/include" "${XT_ROOT}/net/rtc/tirtc/include"
    PRIVATE "${TIRTC}/include")
target_compile_definitions(xt_rtc PRIVATE XIAOTAI_RTC_EXTENDED_SDK=1)

# Build the optional image analyzer with public headers only.
set(analysis "${XT_ROOT}/core/media_plugins/companion")
add_library(xt_analysis OBJECT "${analysis}/analyzer.c" "${analysis}/detector.c" "${analysis}/vision_flame.c")
target_include_directories(xt_analysis PRIVATE "${XT_ROOT}/core/media/include" "${XT_ROOT}/port/include")
target_compile_definitions(xt_analysis PRIVATE XT_IMAGE_MODEL_SLOT=${XT_IMAGE_MODEL_SLOT})
target_compile_options(xt_analysis PRIVATE -Wall -Wextra -Werror=implicit-function-declaration)

xt_module(xt_media core/media/sense/listener.c core/media/sense/speech.c core/media/sense/capture.c
    core/media/sense/wake.c core/media/vision/worker.c core/media/vision/image_model.c
    core/media/src/pipeline.c core/media/stream/video_io.c core/media/stream/prompt.c
    core/media/src/g711.c core/media/src/resample.c core/media/src/mjpeg.c
    core/media/stream/ingress.c core/media/stream/canvas.c core/media/stream/stream.c core/media/stream/pcm.c core/media/stream/h264.c)
include("${XT_ROOT}/product/assets/audio/rings/embed.cmake")
target_include_directories(xt_media PRIVATE "${xt_ring_dir}")
target_include_directories(xt_media PUBLIC "${XT_ROOT}/common/framework/include" "${XT_ROOT}/core/media/include" PRIVATE "${DEPS}/include")
target_sources(xt_media PRIVATE $<TARGET_OBJECTS:xt_analysis>)
target_include_directories(xt_media PRIVATE "${DEPS}/include/opus" "${XT_ROOT}/platforms/common/include")
target_compile_definitions(xt_media PRIVATE XIAOTAI_HAL_AUDIO_TIMING=1 XIAOTAI_MEDIA_STREAM_IO=1 XIAOTAI_MEDIA_SCENE=1 XIAOTAI_MEDIA_IMAGE_ANALYSIS=1
    XT_FEATURE_MODEL_SLOT=${XT_FEATURE_MODEL_SLOT})
target_link_libraries(xt_media PRIVATE xt_hal)

# The native station service owns credentials. 3.0 net owns driver tokens,
# retry, address generations and the event stream. No AP or UART provisioning.
xt_module(xt_net
    net/linux/managed.c net/linux/station.c net/linux/wifi.c net/linux/udp.c net/linux/probe.c
    net/src/backoff.c net/src/companion_at.c net/src/config.c net/src/coprocessor.c net/src/diagnostics.c
    net/src/dns_fallback.c net/src/drivers.c net/src/history.c net/src/link.c net/src/maintenance.c
    net/src/net.c net/src/probe.c net/src/provision.c net/src/scan.c net/src/serial.c
    net/src/serial_forget.c net/src/state.c net/src/store.c net/src/trace.c net/src/trace_at.c
    net/src/wifi_policy.c
    net/src/live_network.c net/src/live_profiles.c net/signaling/src/signal_scan.c net/signaling/src/presence.c
    net/discovery/src/discovery.c net/discovery/src/endpoint_url.c
    net/api/src/cloud_ai_wire.c net/api/src/cloud_protocol.c net/api/src/cloud_contacts.c
    net/api/src/api.c net/api/src/api_http.c net/api/src/cloud_service.c net/api/src/cloud_requests.c
    net/api/src/cloud_notices.c net/api/src/cloud_voip.c
    net/api/src/cloud_binding.c net/api/src/cloud_hw_ctrl.c net/api/src/cloud_rtc.c
    net/api/src/cloud_rtc_control.c net/api/src/cloud_rtc_notifications.c net/api/src/live_pump.c
    net/api/src/cloud_recognition.c net/api/src/recognition_json.c)
target_compile_definitions(xt_net PUBLIC CONFIG_XIAOTAI_NET_PROVISION_PORTAL=0
    CONFIG_XIAOTAI_NET_PROVISION_SERIAL=0 CONFIG_XIAOTAI_NET_WORKER_STACK_BYTES=262144
    PRIVATE XIAOTAI_CLOUD_TIRTC=1 XIAOTAI_CLOUD_RECOGNITION=1 XIAOTAI_LIVE_PACKET_AUDIO=1 XIAOTAI_LIVE_LOCAL_UI=1)
target_include_directories(xt_net PUBLIC "${XT_ROOT}/net/api/include" "${XT_ROOT}/net/rtc/include"
    PRIVATE "${XT_ROOT}/core/media/include" "${XT_ROOT}/net/include"
    "${XT_ROOT}/net/src" "${XT_ROOT}/net/signaling/include" "${XT_ROOT}/net/discovery/include" "${DEPS}/include")
target_link_libraries(xt_net PRIVATE xt_rtc xt_common xt_hal)

include("${XT_ROOT}/core/live/CMakeLists.txt")
xt_module(xt_core
    core/cloud/assembly/live_process.c
    assembly/live_start.c core/cloud/assembly/live_start.c core/cloud/assembly/live_services.c core/cloud/assembly/online.c core/cloud/assembly/online_worker.c
    core/cloud/assembly/binding.c core/cloud/assembly/contact_sync.c core/cloud/assembly/factory_reset.c
    core/cloud/src/cloud.c core/cloud/src/first_bind.c core/cloud/src/live_binding.c
    core/identity/src/identity.c core/identity/src/identity_jobs.c core/identity/src/identity_layout.c
    core/identity/src/fingerprint.c core/identity/src/preferences.c
    core/identity/src/live_choices.c core/identity/src/preferences_record.c core/identity/src/setting_store.c
    core/contacts/src/contacts.c core/intercom/src/intercom.c
    core/call/src/call.c core/call/src/cloud_link.c core/call/src/cloud_sim.c
    core/ai_chat/src/ai_chat.c core/protocol/src/protocol.c
    ${xiaotai_live_sources} ${xiaotai_live_local_sources}
    core/desk/companion/vision_alarm.c core/desk/companion/vision_rules.c core/desk/companion/scene_evidence.c
    core/desk/companion/sound_results.c core/desk/companion/sound_worker.c
    core/cloud/station/live_station.c)
foreach(key XIAOTAI_LIVE_NTP_PRIMARY XIAOTAI_LIVE_NTP_SECONDARY)
    if(DEFINED ${key})
        string(LENGTH "${${key}}" _clock_length)
        if(_clock_length EQUAL 0)
            message(FATAL_ERROR "${key} must not be empty")
        endif()
        target_compile_definitions(xt_core PRIVATE "${key}=\"${${key}}\"")
    endif()
endforeach()
# An explicit empty timezone selects UTC.
if(DEFINED XIAOTAI_LIVE_TIMEZONE)
    target_compile_definitions(xt_core PRIVATE "XIAOTAI_LIVE_TIMEZONE=\"${XIAOTAI_LIVE_TIMEZONE}\"")
endif()
option(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM "Require device-side approval of a valid cloud grant" OFF)
if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
    target_compile_definitions(xt_core PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
endif()
target_compile_definitions(xt_core PRIVATE XIAOTAI_CALL_CLOUD_LINK=1
    XIAOTAI_LIVE_SURFACE_IO=1 XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1
    XIAOTAI_LIVE_LEGACY_IDENTITY_SPACE="identity"
    XIAOTAI_LIVE_LEGACY_FINGERPRINT=XIAOTAI_FINGERPRINT_UPPER_COLON
    XIAOTAI_LIVE_LEGACY_CLIENT_PREFIX=NULL
    "XIAOTAI_BOARD_ID=\"${XIAOTAI_BOARD_ID}\"")
target_include_directories(xt_core PRIVATE
    "${XT_ROOT}/core/desk/companion" "${XT_ROOT}/core/ai_chat/src"
    "${XT_ROOT}/core/cloud/src")
set_property(SOURCE "${XT_ROOT}/assembly/live_start.c" APPEND PROPERTY INCLUDE_DIRECTORIES
    "${XT_ROOT}/hal/include" "${XT_ROOT}/net/include"
    "${XT_ROOT}/app/status_panel/include" "${XT_ROOT}/app/desk_console/include")
# Only the local observation adapter reads the legacy choice record.
set_property(SOURCE "${XT_ROOT}/core/live/src/live_session_observe.c" APPEND PROPERTY
    INCLUDE_DIRECTORIES "${XT_ROOT}/core/identity/src")
foreach(module desk live cloud identity contacts call intercom ai_chat protocol)
    target_include_directories(xt_core PRIVATE "${XT_ROOT}/core/${module}/include")
endforeach()
target_link_libraries(xt_core PUBLIC xt_common xt_media PRIVATE xt_net)

add_dependencies(${XT_LINUX_PROGRAM} xt_peripherals)
target_compile_options(${XT_LINUX_PROGRAM} PRIVATE -Wall -Wextra -Werror)
target_include_directories(${XT_LINUX_PROGRAM} PRIVATE "${XT_GENERATED}" "${XT_ROOT}/port/include" "${XT_ROOT}/port/linux"
    "${XT_ROOT}/net/linux")
target_link_directories(${XT_LINUX_PROGRAM} PRIVATE "${DEPS}/lib" "${MEDIA}/lib")
target_link_options(${XT_LINUX_PROGRAM} PRIVATE "LINKER:-u,xiaotai_media_prompt_start"
    "-Wl,-rpath-link,${DEPS}/lib" "-Wl,-rpath-link,${MEDIA}/lib")
target_link_libraries(${XT_LINUX_PROGRAM} PRIVATE -Wl,--start-group
    xt_ui xt_companion xt_lcd_kit xt_ui_core xt_ui_base xt_core xt_media xt_common xt_hal xt_net xt_rtc xt_platform xt_device xt_lvgl
    "${TIRTC}/lib/libTiRTC.a" -Wl,--end-group
    cjson mosquitto curl ssl crypto opus jpeg atomic dl rt m pthread)

if(XT_KWS)
    add_dependencies(xt_media xt_wake_assets)
    target_sources(xt_media PRIVATE "${XT_ROOT}/core/media/sense/kws_features.c"
        "${XT_ROOT}/core/media/sense/classifier.c")
    target_include_directories(xt_media PRIVATE "${wake_dir}")
    target_compile_definitions(xt_media PUBLIC XT_WAKE_MODEL=1)
    target_link_libraries(${XT_LINUX_PROGRAM} PRIVATE xt_wake "${tflm}" m)
    set_property(TARGET ${XT_LINUX_PROGRAM} PROPERTY LINKER_LANGUAGE CXX)
    target_link_options(${XT_LINUX_PROGRAM} PRIVATE -static-libstdc++ -static-libgcc)
elseif(XT_KWS_XIAOZHI)
    include("${XT_ROOT}/core/media/sense/xiaozhi.cmake")
    set(wake_dir "${XT_GENERATED}/wake")
    set(model "${wake_dir}/xiaozhi_${XT_KWS_XIAOZHI}.c")
    add_custom_target(xt_wake_assets
        COMMAND "${Python3_EXECUTABLE}" "${XT_ROOT}/tools/firmware/fetch_xiaozhi_wake_models.py"
            --offline --cache-dir "${XT_XIAOZHI_CACHE}" --model "xzwk-v1-${XT_KWS_XIAOZHI}.xzwk"
            --embed-out "${model}"
        BYPRODUCTS "${model}" VERBATIM)
    add_dependencies(xt_media xt_wake_assets)
    xt_add_xiaozhi(xt_media "${model}" "${XT_WAKE_PHRASE}")
    # Existing consumers use this as a capability flag. Inside xt_media
    # it selects Voicute, so keep it off the producer's compile line.
    target_compile_definitions(xt_media INTERFACE XT_WAKE_MODEL=1)
endif()

set(wake_manifest "${KWS_RUNTIME}/build-manifest.txt")
if(XT_KWS_XIAOZHI)
    set(wake_manifest "${wake_dir}/xiaozhi-manifest.txt")
endif()
add_custom_target(xt_receipt ALL
    COMMAND "${Python3_EXECUTABLE}" "${BSP}/tools/receipt.py"
        "${CMAKE_BINARY_DIR}" "${XT_GENERATED}" "${XT_LABEL}"
        "$<OR:$<BOOL:${XT_KWS}>,$<BOOL:${XT_KWS_XIAOZHI}>>" "$<BOOL:${XT_RKNN}>" "$<BOOL:${XT_RGA}>"
        "${wake_manifest}"
    DEPENDS ${XT_LINUX_PROGRAM} xt_peripherals tirtc-supervisor
    BYPRODUCTS "${CMAKE_BINARY_DIR}/features.json" VERBATIM)

# Standalone integration tests. They reuse the exact release archives and ABI.
# None is a dependency of the program, the default build or the package.
add_custom_target(xt_arm_tests)
function(xt_arm_test name source)
    set(target "xt_test_${name}")
    add_executable(${target} EXCLUDE_FROM_ALL "${XT_ROOT}/${source}")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    target_include_directories(${target} PRIVATE
        "${XT_ROOT}/port/include" "${XT_ROOT}/port/linux/include"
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
xt_arm_test(station_values net/tests/live_profiles_test.c)
target_compile_definitions(xt_test_station_values PRIVATE XIAOTAI_LIVE_LOCAL_UI=1)
target_include_directories(xt_test_station_values PRIVATE "${XT_ROOT}/net/src" "${XT_ROOT}/net/include")
xt_arm_test(cover hal/tests/managed/cover_test.c)
target_include_directories(xt_test_cover PRIVATE "${XT_ROOT}/hal/adapters" "${XT_ROOT}/port/linux")
target_compile_definitions(xt_test_cover PRIVATE XIAOTAI_HAL_SCALER=1)
target_sources(xt_test_cover PRIVATE "${XT_ROOT}/hal/src/scaler.c" "${XT_ROOT}/port/linux/cover_stream.c")
xt_arm_test(queue core/media/tests/terminal_queue_test.c)
target_include_directories(xt_test_queue PRIVATE "${XT_ROOT}/platforms/common/include")
xt_arm_test(http_stream port/linux/tests/http_stream_test.c)
xt_arm_test(transport port/linux/tests/transport_test.c)
xt_arm_test(mqtt_cycles port/linux/tests/mqtt_lifecycle_test.c)
target_link_options(xt_test_mqtt_cycles PRIVATE -Wl,--wrap=mosquitto_loop_write -Wl,--wrap=mosquitto_connect -Wl,--wrap=mosquitto_subscribe_multiple
    -Wl,--wrap=mosquitto_publish -Wl,--wrap=mosquitto_publish_callback_set)
target_link_options(xt_test_transport PRIVATE -Wl,--wrap=curl_slist_append -Wl,--wrap=curl_slist_free_all -Wl,--wrap=free)
xt_arm_test(packet net/api/tests/cloud_packet_test.c)
target_sources(xt_test_packet PRIVATE "${XT_ROOT}/port/host/http.c" "${XT_ROOT}/port/host/kv_memory.c")
target_include_directories(xt_test_packet PRIVATE "${XT_ROOT}/port/common" "${XT_ROOT}/port/host/include")
target_link_options(xt_test_packet PRIVATE
    -Wl,--wrap=xiaotai_clock_synced,--wrap=xiaotai_clock_unix_ms,--wrap=xiaotai_random)
xt_arm_test(cloud net/api/tests/linux_cloud_test.c)
foreach(fixture xt_test_packet xt_test_cloud)
    target_sources(${fixture} PRIVATE "${XT_ROOT}/net/api/tests/cloud_packet_replay.c")
    target_include_directories(${fixture} PRIVATE "${XT_ROOT}/net/rtc/tirtc/include" "${XT_ROOT}/net/rtc/include")
    target_link_libraries(${fixture} PRIVATE -Wl,--start-group xt_rtc "${TIRTC}/lib/libTiRTC.a" xt_common xt_platform -Wl,--end-group)
endforeach()
xt_arm_test(integrated_av hal/tests/integrated_av_test.c)
xt_arm_test(stream core/media/tests/stream_test.c)
foreach(fixture xt_test_integrated_av xt_test_stream)
    target_include_directories(${fixture} PRIVATE "${XT_ROOT}/hal/adapters")
    target_compile_definitions(${fixture} PRIVATE XIAOTAI_HAL_AUDIO_TIMING=1)
    # Keep the synthetic PCM/camera driver isolated from the OEM loader.
    target_sources(${fixture} PRIVATE "${XT_ROOT}/port/linux/chip.c")
endforeach()
target_compile_definitions(xt_test_integrated_av PRIVATE XIAOTAI_PORT_DISPLAY=1 XIAOTAI_PORT_TOUCH=1)
target_link_options(xt_test_stream PRIVATE -Wl,--wrap=xiaotai_hal_audio_output)
# Exercise the same optional owner and worker code as the application.
# These fixtures supply their own state and do not start the live product.
function(xt_desk_replay name test)
    xt_arm_test(${name} "${test}")
    set(target "xt_test_${name}")
    foreach(file IN LISTS ARGN)
        target_sources(${target} PRIVATE "${XT_ROOT}/${file}")
    endforeach()
    target_include_directories(${target} PRIVATE
        "${XT_ROOT}/core/desk/include" "${XT_ROOT}/core/live/src" "${XT_ROOT}/core/desk/companion"
        "${XT_ROOT}/core/ai_chat/src" "${XT_ROOT}/core/ai_chat/include" "${XT_ROOT}/core/identity/src"
        "${XT_ROOT}/core/identity/include" "${XT_ROOT}/core/cloud/include" "${XT_ROOT}/core/room/include"
        "${XT_ROOT}/net/api/src" "${XT_ROOT}/net/include" "${XT_ROOT}/net/rtc/include")
    target_compile_definitions(${target} PRIVATE XIAOTAI_LIVE_PACKET_AUDIO=1 XIAOTAI_LIVE_LOCAL_UI=1)
endfunction()
xt_desk_replay(ai_turn tests/host/terminal/turn_test.c)
xt_desk_replay(local_profile core/live/tests/live_session_profile_test.c)
xt_desk_replay(ringing tests/host/terminal/ringing_test.c)
foreach(replay xt_test_local_profile xt_test_ringing)
    target_compile_definitions(${replay} PRIVATE $<TARGET_PROPERTY:xt_core,COMPILE_DEFINITIONS>)
    target_link_options(${replay} PRIVATE -Wl,--wrap=xiaotai_run -Wl,--wrap=live_ota_held_locked)
    target_link_libraries(${replay} PRIVATE -Wl,--start-group
        xt_core xt_net xt_rtc xt_common xt_media xt_hal xt_platform xt_device "${TIRTC}/lib/libTiRTC.a" -Wl,--end-group)
    if(XT_KWS)
        target_link_libraries(${replay} PRIVATE xt_wake "${tflm}" m)
    endif()
endforeach()
target_link_options(xt_test_ringing PRIVATE -Wl,--wrap=xiaotai_timer_start -Wl,--wrap=xiaotai_timer_cancel
    -Wl,--wrap=xiaotai_lease_request -Wl,--wrap=live_sess_add_call_notice -Wl,--wrap=live_sess_start_call_notices)
xt_desk_replay(call_inputs core/live/tests/live_session_inputs_test.c core/live/src/live_session_inputs.c)
xt_desk_replay(observation core/live/tests/live_session_observe_test.c
    core/live/src/live_session_observe.c core/desk/companion/vision_alarm.c
    core/desk/companion/scene_evidence.c core/desk/companion/vision_rules.c)
target_compile_definitions(xt_test_observation PRIVATE XT_WAKE_MODEL=1)
xt_desk_replay(sound_worker core/live/tests/live_session_sound_test.c
    core/live/src/live_session_sound.c core/desk/companion/sound_results.c core/desk/companion/sound_worker.c)
target_link_options(xt_test_sound_worker PRIVATE -Wl,--wrap=xiaotai_task_exit)
xt_desk_replay(local_handoff core/live/tests/live_session_watch_test.c core/live/src/live_session_watch.c)
foreach(fixture xt_test_observation xt_test_sound_worker xt_test_local_handoff)
    target_link_options(${fixture} PRIVATE -Wl,--wrap=xiaotai_time_us)
endforeach()

xt_arm_test(sound core/media/tests/sound_test.c)
target_link_options(xt_test_sound PRIVATE -Wl,--wrap=xiaotai_mem_calloc)
xt_arm_test(vision core/media/tests/vision_test.c)
foreach(fixture xt_test_stream xt_test_vision)
    target_include_directories(${fixture} PRIVATE "${XT_ROOT}/platforms/common/include" "${DEPS}/include/opus")
    target_compile_definitions(${fixture} PRIVATE XIAOTAI_MEDIA_STREAM_IO=1)
endforeach()
# Use the model-free HAL backend as in the host observation fixture.
target_include_directories(xt_test_vision PRIVATE "${analysis}")
target_sources(xt_test_vision PRIVATE "${XT_ROOT}/hal/src/tensor.c")
target_compile_definitions(xt_test_vision PRIVATE XIAOTAI_HAL_AUDIO_TIMING=1 XIAOTAI_MEDIA_SCENE=1 XIAOTAI_MEDIA_IMAGE_ANALYSIS=1)
target_link_options(xt_test_vision PRIVATE -Wl,--wrap=xt_detector_open)
xt_arm_test(canvas core/media/tests/canvas_test.c)
# Select the same software fallback as the host fixture, without any hardware.
target_sources(xt_test_canvas PRIVATE "${XT_ROOT}/hal/src/video_decoder.c")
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
