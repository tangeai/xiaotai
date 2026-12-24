# SPDX-License-Identifier: MIT
# The board, compiler and include roots are supplied by tools/build_linux.py.
get_filename_component(XT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(BSP "${CMAKE_CURRENT_LIST_DIR}")
set(SDK "$ENV{SDK_ROOT}")
set(TIRTC "$ENV{TIRTC}")
set(MEDIA "${SDK}/output/out/media_out" CACHE PATH "Built MPI and ISP headers and libraries")
set(DEPS "${BSP}/.deps/media/install" CACHE PATH "External Opus, Mosquitto and JPEG prefix")
set(LVGL "${BSP}/.deps/lvgl" CACHE PATH "Verified LVGL source subset")
set(RGA "${SDK}/media/rga/out" CACHE PATH "Optional hardware image scaler prefix")
set(UI "${XT_ROOT}/app/terminal")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
if(NOT EXISTS "${TIRTC}/lib/libTiRTC.a" OR NOT EXISTS "${LVGL}/lvgl.h")
    message(FATAL_ERROR "Use the pinned inputs prepared by tools/build_linux.py")
endif()
if(NOT CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "arm")
    message(FATAL_ERROR "Choose the embedded Linux cross toolchain")
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_C_FLAGS_RELEASE "-O2 -g -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -g -DNDEBUG")
add_compile_options(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -pthread
    -fstack-protector-strong -ffunction-sections -fdata-sections -fno-strict-aliasing
    "-ffile-prefix-map=${XT_ROOT}=." "-ffile-prefix-map=${CMAKE_BINARY_DIR}=build"
    "-ffile-prefix-map=${SDK}=sdk" "-ffile-prefix-map=${DEPS}=deps"
    "-ffile-prefix-map=${TIRTC}=rtc" "-ffile-prefix-map=${LVGL}=lvgl")
add_link_options(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -pthread
    -Wl,--gc-sections -Wl,-z,relro,-z,now -Wl,--disable-new-dtags)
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

add_executable(tirtc-supervisor "${BSP}/supervisor.c")
target_compile_options(tirtc-supervisor PRIVATE -Wall -Wextra)
file(GLOB_RECURSE lv_src CONFIGURE_DEPENDS "${LVGL}/src/*.c")
add_library(xt_lvgl STATIC ${lv_src})
target_include_directories(xt_lvgl PUBLIC "${LVGL}" "${UI}/config")
target_compile_definitions(xt_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
set(font_dir "${CMAKE_CURRENT_BINARY_DIR}/fonts")
set(font_sources)
foreach(size 24 28 36 clock_112)
    list(APPEND font_sources "${font_dir}/ui_font_${size}.c")
endforeach()
file(GLOB font_archives CONFIGURE_DEPENDS "${UI}/assets/fonts/*.c.gz")
add_custom_command(OUTPUT ${font_sources} "${font_dir}/wechat_qr.h"
    COMMAND "${Python3_EXECUTABLE}" "${UI}/tools/assets.py" "${font_dir}"
    DEPENDS "${UI}/tools/assets.py" ${font_archives} "${UI}/assets/fonts/generated.json" "${UI}/assets/wx_xiaotai.png"
    VERBATIM)
add_library(xt_fonts STATIC ${font_sources} "${font_dir}/wechat_qr.h")
target_include_directories(xt_fonts PRIVATE "${UI}/src")
target_link_libraries(xt_fonts PUBLIC xt_lvgl)
set_target_properties(xt_fonts PROPERTIES JOB_POOL_COMPILE large_source)
xt_module(xt_ui app/terminal/src/entry.c app/terminal/src/console.c app/terminal/src/app_ui.c app/terminal/src/ui_expression.c app/terminal/src/ui_platform.c)
target_include_directories(xt_ui PRIVATE "${font_dir}" "${XT_ROOT}/common/json/include" "${UI}/src" "${UI}/include"
    "${XT_ROOT}/common/framework/include" "${XT_ROOT}/app/contract/include" "${XT_ROOT}/common/contract/include")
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
    common/framework/src/runtime.c common/framework/src/framework.c common/framework/src/settings.c common/framework/src/commands.c
    common/json/src/json_parse.c common/json/src/json_query.c common/json/src/json_write.c)
target_compile_definitions(xt_common PUBLIC XIAOTAI_FRAMEWORK_RESOURCE_LEASES=1)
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
target_include_directories(xt_media PUBLIC "${XT_ROOT}/common/contract/include" "${XT_ROOT}/core/media/include" PRIVATE "${DEPS}/include")
target_link_libraries(xt_media PRIVATE xt_hal)
xt_module(xt_device port/linux/rv1106/program.c port/linux/rv1106/arguments.c
    port/linux/rv1106/config.c port/linux/rv1106/vision_person.c
    port/linux/rv1106/attach.c port/linux/rv1106/display.c port/linux/rv1106/wifi.c)
target_compile_definitions(xt_device PRIVATE _GNU_SOURCE)
target_include_directories(xt_device PRIVATE "${XT_ROOT}/port/linux")
target_include_directories(xt_device SYSTEM PRIVATE "${DEPS}/include")

add_library(xt_peripherals SHARED "${BSP}/av.c" "${BSP}/media_lease.c" "${BSP}/scaler.c" "${BSP}/peripherals.c")
set_target_properties(xt_peripherals PROPERTIES OUTPUT_NAME xt-peripherals
    C_VISIBILITY_PRESET hidden INSTALL_RPATH "$ORIGIN")
target_compile_definitions(xt_peripherals PRIVATE _GNU_SOURCE)
target_compile_options(xt_peripherals PRIVATE -Wall -Wextra -Werror=implicit-function-declaration)
target_include_directories(xt_peripherals PRIVATE "${XT_ROOT}/port/include")
target_include_directories(xt_peripherals SYSTEM PRIVATE "${MEDIA}/include" "${DEPS}/include")
target_link_directories(xt_peripherals PRIVATE "${DEPS}/lib" "${MEDIA}/lib")
target_link_options(xt_peripherals PRIVATE -Wl,-z,defs "-Wl,-rpath-link,${DEPS}/lib" "-Wl,-rpath-link,${MEDIA}/lib")
target_link_libraries(xt_peripherals PRIVATE rockit rkaiq atomic m pthread rt dl)
file(GLOB_RECURSE isp_headers FOLLOW_SYMLINKS "${MEDIA}/include/rkaiq/*.h")
set(isp_inc "${MEDIA}/include/rkaiq" "${MEDIA}/include/rkaiq/xcore")
foreach(header IN LISTS isp_headers)
    get_filename_component(dir "${header}" DIRECTORY)
    list(APPEND isp_inc "${dir}")
endforeach()
list(REMOVE_DUPLICATES isp_inc)
target_include_directories(xt_peripherals SYSTEM PRIVATE ${isp_inc})
if(XT_RGA)
    target_include_directories(xt_peripherals SYSTEM PRIVATE "${RGA}/include/rga")
    target_compile_definitions(xt_peripherals PRIVATE APP_VIDEO_RGA=1)
endif()

xt_module(xt_platform port/linux/console.c port/common/console_text.c
    port/linux/process.c port/linux/local.c port/linux/os.c port/linux/sys.c port/linux/clock.c port/common/clock_gate.c port/linux/worker.c port/linux/mem.c
    port/linux/kv_file.c port/linux/http.c port/linux/mqtt.c port/common/http_rules.c port/common/mqtt_config.c port/common/mqtt_stop.c
    port/common/kv_worker.c port/common/log_gate.c port/common/log_store.c)
target_include_directories(xt_platform PRIVATE "${XT_ROOT}/port/common" "${DEPS}/include")

# The native station service owns credentials. 3.0 net owns driver tokens,
# retry, address generations and the event stream. No AP or UART provisioning.
xt_module(xt_net
    net/linux/managed.c net/linux/udp.c net/linux/probe.c
    net/src/backoff.c net/src/companion_at.c net/src/config.c net/src/coprocessor.c net/src/diagnostics.c
    net/src/dns_fallback.c net/src/drivers.c net/src/history.c net/src/link.c net/src/maintenance.c
    net/src/net.c net/src/probe.c net/src/provision.c net/src/scan.c net/src/serial.c
    net/src/serial_forget.c net/src/state.c net/src/store.c net/src/trace.c net/src/trace_at.c
    net/src/wifi_policy.c
    net/api/src/api.c net/api/src/api_call.c net/api/src/api_http.c net/discovery/src/discovery.c
    net/discovery/src/endpoint_url.c net/terminal/src/runtime.c net/terminal/src/cloud.c net/terminal/src/channel.c
    net/terminal/src/service_actions.c net/terminal/src/service_profile.c
    net/terminal/src/access_store.c net/terminal/src/binding.c net/terminal/src/service_session.c
    net/terminal/src/analysis.c net/terminal/src/analysis_parse.c
    net/terminal/src/protocol.c net/terminal/src/wire.c net/terminal/src/link.c)
target_compile_definitions(xt_net PUBLIC CONFIG_XIAOTAI_NET_PROVISION_PORTAL=0
    CONFIG_XIAOTAI_NET_PROVISION_SERIAL=0 CONFIG_XIAOTAI_NET_WORKER_STACK_BYTES=262144)
target_include_directories(xt_net PUBLIC "${XT_ROOT}/net/api/include"
    PRIVATE "${XT_ROOT}/core/media/include" "${XT_ROOT}/net/include" "${XT_ROOT}/net/terminal/include"
    "${XT_ROOT}/net/src" "${XT_ROOT}/net/discovery/include" "${DEPS}/include")
target_link_libraries(xt_net PRIVATE xt_rtc xt_common xt_hal)

xt_module(xt_core core/terminal/src/entry.c core/identity/src/identity.c core/identity/src/identity_jobs.c
    core/identity/src/identity_layout.c core/identity/src/fingerprint.c core/identity/src/preferences.c
    core/identity/src/preferences_record.c core/identity/src/setting_store.c core/terminal/src/model.c
    core/terminal/src/intents.c core/terminal/src/ui_state.c core/terminal/src/ui_contract.c core/terminal/src/provisioning.c
    core/cloud/src/first_bind.c core/terminal/src/approval.c
    core/terminal/src/access.c core/terminal/src/session.c core/terminal/src/invitations.c
    core/terminal/src/monitor.c core/terminal/src/recognition.c
    core/terminal/src/vision_alarm.c core/terminal/src/room.c core/terminal/src/conversation.c core/terminal/src/preferences.c)
target_include_directories(xt_core PUBLIC "${XT_ROOT}/core/terminal/include"
    PRIVATE "${XT_ROOT}/core/identity/include" "${XT_ROOT}/core/identity/src" "${XT_ROOT}/core/cloud/src")
target_link_libraries(xt_core PUBLIC xt_common xt_media PRIVATE xt_net)

add_executable(luckfox-tirtc "${XT_ROOT}/firmware/linux/main.c")
add_dependencies(luckfox-tirtc xt_peripherals)
target_compile_options(luckfox-tirtc PRIVATE -Wall -Wextra -Werror)
target_include_directories(luckfox-tirtc PRIVATE "${XT_ROOT}/port/include")
target_link_directories(luckfox-tirtc PRIVATE "${DEPS}/lib" "${MEDIA}/lib")
target_link_options(luckfox-tirtc PRIVATE "-Wl,-rpath-link,${DEPS}/lib" "-Wl,-rpath-link,${MEDIA}/lib")
target_link_libraries(luckfox-tirtc PRIVATE -Wl,--start-group
    xt_ui xt_core xt_media xt_common xt_hal xt_net xt_rtc xt_platform xt_device xt_fonts xt_lvgl
    "${TIRTC}/lib/libTiRTC.a" -Wl,--end-group
    cjson mosquitto curl ssl crypto opus jpeg atomic dl rt m pthread)
if(XT_RGA)
    target_link_directories(xt_peripherals PRIVATE "${RGA}/lib")
    target_link_libraries(xt_peripherals PRIVATE rga)
endif()

set(XT_LABEL "xt-local" CACHE STRING "Local deployment label")
set(XT_RKNN "" CACHE PATH "External directory containing rknn_api.h")
if(XT_RKNN)
    if(NOT EXISTS "${XT_RKNN}/rknn_api.h")
        message(FATAL_ERROR "XT_RKNN must contain the official rknn_api.h")
    endif()
    target_include_directories(xt_device SYSTEM PRIVATE "${XT_RKNN}")
    target_compile_definitions(xt_device PRIVATE APP_WITH_RKNN=1)
endif()

option(XT_KWS "Include the separately licensed v9.3 local wake model" OFF)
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
        COMMAND "${Python3_EXECUTABLE}" "${BSP}/scripts/embed-kws-model.py"
            "${XT_WAKE_PROFILE}" "${KWS_INPUT}" "${wake_dir}"
        BYPRODUCTS "${wake_dir}/kws_model_data.inc" "${wake_dir}/head.h"
            "${wake_dir}/xt_wake_profile.h" "${wake_dir}/profile.json" VERBATIM)
    add_library(xt_wake STATIC "${BSP}/kws_model.cpp")
    add_dependencies(xt_wake xt_wake_assets)
    add_dependencies(xt_media xt_wake_assets)
    target_compile_features(xt_wake PRIVATE cxx_std_17)
    target_compile_options(xt_wake PRIVATE -fno-exceptions -fno-rtti -fno-threadsafe-statics)
    target_include_directories(xt_wake PRIVATE "${XT_ROOT}/port/include" "${wake_dir}")
    target_include_directories(xt_wake SYSTEM PRIVATE "${KWS_RUNTIME}/include")
    target_compile_definitions(xt_wake PRIVATE TFLM_REMOVE_VIRTUAL_DELETE TF_LITE_DISABLE_X86_NEON
        FLATBUFFERS_LOCALE_INDEPENDENT=0 FLATBUFFERS_PREFER_PRINTF=1)
    target_compile_definitions(xt_hal PRIVATE XIAOTAI_HAL_WAKE_INFERENCE=1)
    target_sources(xt_hal PRIVATE "${XT_ROOT}/hal/src/wake_inference.c")
    target_sources(xt_media PRIVATE "${XT_ROOT}/core/media/sense/kws_features.c")
    target_include_directories(xt_media PRIVATE "${wake_dir}")
    target_compile_definitions(xt_media PUBLIC XT_WAKE_MODEL=1)
    target_link_libraries(luckfox-tirtc PRIVATE xt_wake "${tflm}" m)
    set_property(TARGET luckfox-tirtc PROPERTY LINKER_LANGUAGE CXX)
    target_link_options(luckfox-tirtc PRIVATE -static-libstdc++ -static-libgcc)
endif()

add_custom_target(xt_receipt ALL
    COMMAND "${Python3_EXECUTABLE}" "${BSP}/tools/receipt.py"
        "${CMAKE_BINARY_DIR}" "${XT_GENERATED}" "${XT_LABEL}"
        "$<BOOL:${XT_KWS}>" "$<BOOL:${XT_RKNN}>" "$<BOOL:${XT_RGA}>"
        "${KWS_RUNTIME}/build-manifest.txt"
    DEPENDS luckfox-tirtc xt_peripherals tirtc-supervisor
    BYPRODUCTS "${CMAKE_BINARY_DIR}/features.json" VERBATIM)

# Public surface/pointer replay using the same LVGL and fonts as the device.
add_executable(xt_panel_replay EXCLUDE_FROM_ALL "${XT_ROOT}/tests/host/terminal/panel_replay.c")
target_include_directories(xt_panel_replay PRIVATE "${UI}/include" "${XT_ROOT}/common/framework/include"
    "${XT_ROOT}/port/include" "${XT_ROOT}/app/contract/include" "${XT_ROOT}/common/contract/include")
target_compile_options(xt_panel_replay PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(xt_panel_replay PRIVATE xt_ui m)

# Standalone integration tests. They reuse the exact release archives and ABI.
# None is a dependency of the program, the default build or the package.
add_custom_target(xt_arm_tests)
function(xt_arm_test name source)
    set(target "xt_test_${name}")
    add_executable(${target} EXCLUDE_FROM_ALL "${XT_ROOT}/${source}")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    target_include_directories(${target} PRIVATE
        "${XT_ROOT}/port/include" "${XT_ROOT}/port/linux/include"
        "${XT_ROOT}/net/terminal/include" "${XT_ROOT}/net/terminal/src"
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
xt_arm_test(access net/terminal/tests/access_store_test.c)
xt_arm_test(protocol net/terminal/tests/protocol_test.c)
xt_arm_test(transport port/linux/tests/transport_test.c)
xt_arm_test(mqtt_cycles port/linux/tests/mqtt_lifecycle_test.c)
xt_arm_test(binding net/terminal/tests/binding_test.c)
xt_arm_test(cloud net/terminal/tests/cloud_test.c)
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
