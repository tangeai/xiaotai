# SPDX-License-Identifier: MIT
# The board, compiler and include roots are supplied by tools/build_linux.py.
set(BSP "${CMAKE_CURRENT_LIST_DIR}")
set(SDK "$ENV{SDK_ROOT}")
set(TIRTC "$ENV{TIRTC}")
set(MEDIA "${SDK}/output/out/media_out" CACHE PATH "Built MPI and ISP headers and libraries")
set(DEPS "${BSP}/.deps/media/install" CACHE PATH "External Opus, Mosquitto and JPEG prefix")
set(LVGL "${BSP}/.deps/lvgl" CACHE PATH "Verified LVGL source subset")
set(RGA "${SDK}/media/rga/out" CACHE PATH "Optional hardware image scaler prefix")
set(XT_LINUX_PROGRAM "luckfox-tirtc")
if(NOT EXISTS "${TIRTC}/lib/libTiRTC.a" OR NOT EXISTS "${LVGL}/lvgl.h")
    message(FATAL_ERROR "Use the pinned inputs prepared by tools/build_linux.py")
endif()
if(NOT CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "arm")
    message(FATAL_ERROR "Choose the embedded Linux cross toolchain")
endif()

add_compile_options(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -pthread
    -fstack-protector-strong -ffunction-sections -fdata-sections -fno-strict-aliasing
    "-ffile-prefix-map=${XT_ROOT}=." "-ffile-prefix-map=${CMAKE_BINARY_DIR}=build"
    "-ffile-prefix-map=${SDK}=sdk" "-ffile-prefix-map=${DEPS}=deps"
    "-ffile-prefix-map=${TIRTC}=rtc" "-ffile-prefix-map=${LVGL}=lvgl")
add_link_options(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -pthread
    -Wl,--gc-sections -Wl,-z,relro,-z,now -Wl,--disable-new-dtags)

add_executable(tirtc-supervisor "${BSP}/supervisor.c")
target_compile_options(tirtc-supervisor PRIVATE -Wall -Wextra)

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
target_include_directories(xt_peripherals PRIVATE "${XT_ROOT}/port/include" "${XT_ROOT}/port/linux/include")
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

xt_module(xt_platform port/linux/av_streams.c port/linux/panel_stream.c
    port/linux/console.c port/common/console_text.c
    port/linux/process.c port/linux/local.c port/linux/os.c port/linux/sys.c port/linux/clock.c port/common/clock_gate.c port/linux/worker.c port/linux/mem.c
    port/linux/kv_file.c port/linux/http.c port/linux/mqtt.c port/common/http_rules.c port/common/mqtt_config.c port/common/mqtt_stop.c
    port/common/kv_worker.c port/common/log_gate.c port/common/log_store.c)
target_include_directories(xt_platform PRIVATE "${XT_ROOT}/port/common" "${DEPS}/include")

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
    target_compile_features(xt_wake PRIVATE cxx_std_17)
    target_compile_options(xt_wake PRIVATE -fno-exceptions -fno-rtti -fno-threadsafe-statics)
    target_include_directories(xt_wake PRIVATE "${XT_ROOT}/port/include" "${wake_dir}")
    target_include_directories(xt_wake SYSTEM PRIVATE "${KWS_RUNTIME}/include")
    target_compile_definitions(xt_wake PRIVATE TFLM_REMOVE_VIRTUAL_DELETE TF_LITE_DISABLE_X86_NEON
        FLATBUFFERS_LOCALE_INDEPENDENT=0 FLATBUFFERS_PREFER_PRINTF=1)
endif()
