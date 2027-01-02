# SPDX-License-Identifier: MIT
# Host build of the 3.0 port (port/) and common capabilities (common/): every
# module compiles without ESP-IDF against the host port and runs its own tests
# under the sanitizers. tools/run_3_0_host_tests.py wraps configure, build and
# CTest (and the unsanitized pass for stack measurements).
cmake_minimum_required(VERSION 3.16)
project(xiaotai_3_0_host C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(XIAOTAI_HOST_TESTS "Build and register each module's tests/ directory" ON)
option(XIAOTAI_HOST_LUA_UI "Build the optional Lua UI and its control replay" OFF)

include("${CMAKE_CURRENT_LIST_DIR}/xiaotai_host.cmake")
if(APPLE OR (UNIX AND XIAOTAI_HOST_SANITIZE))
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()
if(APPLE)
    # Do not pass GNU --wrap flags to Apple ld or change shared libraries.
    set(wrapper "${CMAKE_CURRENT_LIST_DIR}/support/darwin_link.py")
    set(CMAKE_C_LINK_EXECUTABLE "\"${Python3_EXECUTABLE}\" \"${wrapper}\" ${CMAKE_C_LINK_EXECUTABLE}")
endif()
enable_testing()
file(REMOVE "${CMAKE_BINARY_DIR}/host-stack-tests.txt")
add_compile_options(${XIAOTAI_HOST_COMPILE_OPTIONS})
add_link_options(${XIAOTAI_HOST_LINK_OPTIONS})
xiaotai_host_components(selected)
xiaotai_host_require(${selected})
if(XIAOTAI_HOST_TESTS)
    # The cloud lifecycle fixture also builds the companion root with fake providers.
    target_sources(assembly_companion_lifecycle PRIVATE assembly_presenter_test.c)
    target_include_directories(assembly_companion_lifecycle PRIVATE "${XIAOTAI_ROOT}/app/status_panel/include")
    foreach(mode IN ITEMS companion panel headless)
        set(target assembly_presenter_${mode})
        add_executable(${target} assembly_presenter_test.c "${XIAOTAI_ROOT}/assembly/live_start.c")
        target_compile_definitions(${target} PRIVATE TEST_PRESENTER_START=1
            XIAOTAI_LIVE_COMPANION=$<NOT:$<STREQUAL:${mode},panel>>
            XIAOTAI_LIVE_HEADLESS_KEY=$<STREQUAL:${mode},headless>)
        target_include_directories(${target} PRIVATE "${XIAOTAI_ROOT}/app/status_panel/include"
            "${XIAOTAI_ROOT}/app/desk_console/include" "${XIAOTAI_ROOT}/hal/include"
            "${XIAOTAI_ROOT}/net/include" $<TARGET_PROPERTY:xiaotai_live_start,INTERFACE_INCLUDE_DIRECTORIES>)
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES LABELS assembly TIMEOUT 10)
    endforeach()
    if(TARGET lvgl::lvgl AND (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
        add_executable(companion_presenter
            "${XIAOTAI_ROOT}/app/ui_core/tests/companion_presenter_test.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_start.c")
        target_include_directories(companion_presenter PRIVATE support "${XIAOTAI_ROOT}/app/ui_core/src")
        target_link_libraries(companion_presenter PRIVATE
            xiaotai_companion_ui xiaotai_theme_lcd320 xiaotai_theme_lcd480)
        target_link_options(companion_presenter PRIVATE LINKER:--wrap=xiaotai_framework_active)
        set_target_properties(companion_presenter PROPERTIES LINKER_LANGUAGE C)
        add_test(NAME companion_presenter COMMAND companion_presenter)
        set_tests_properties(companion_presenter PROPERTIES LABELS "ui_core;companion_ui" TIMEOUT 10)
    endif()
endif()
if(XIAOTAI_HOST_TESTS AND EXISTS "${XIAOTAI_ROOT}/app/ui_themes/tests/CMakeLists.txt")
    add_subdirectory("${XIAOTAI_ROOT}/app/ui_themes/tests" "${CMAKE_BINARY_DIR}/components/app/ui_themes/tests")
endif()
if(NOT XIAOTAI_HOST_SANITIZE)
    return()
endif()

if(XIAOTAI_HOST_TESTS)
    add_subdirectory("${XIAOTAI_ROOT}/app/headless_key/tests" "${CMAKE_BINARY_DIR}/components/app/headless_key/tests")
endif()

if(XIAOTAI_HOST_LUA_UI)
    if(NOT TARGET lvgl::lvgl)
        message(FATAL_ERROR "XIAOTAI_HOST_LUA_UI requires XIAOTAI_HOST_LVGL9")
    endif()
    target_compile_definitions(lvgl PUBLIC LV_USE_FLOAT=1 LV_GRADIENT_MAX_STOPS=4
                               LV_FONT_MONTSERRAT_20=1 LV_FONT_MONTSERRAT_28=1)
    xiaotai_host_require(xiaotai_lua_ui)
endif()

if(UNIX AND XIAOTAI_HOST_TESTS)
    add_test(NAME platform_features
        COMMAND "${Python3_EXECUTABLE}" "${XIAOTAI_ROOT}/firmware/esp-idf/app/tests/test_platform_features.py")
    set_tests_properties(platform_features PROPERTIES TIMEOUT 120 LABELS host)
    add_test(NAME beken_ui_assembly
        COMMAND "${Python3_EXECUTABLE}" "${XIAOTAI_ROOT}/firmware/beken/app/tests/test_ui_assembly.py")
    set_tests_properties(beken_ui_assembly PROPERTIES TIMEOUT 120 LABELS host)
endif()

# Replay the same public contract with the real display and companion providers.
xiaotai_host_test(framework_live_accel
    SOURCES live_accel_test.c live_accel_contract_test.c
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_start.c"
    LINK xiaotai_hal xiaotai_companion_ui xiaotai_theme_lcd320 xiaotai_theme_lcd480)
set(live_provider_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
    "-I${XIAOTAI_ROOT}/common/framework/include"
    "-I${XIAOTAI_ROOT}/port/include"
    "-I${XIAOTAI_ROOT}/port/host/include"
    "-I${XIAOTAI_ROOT}/app/status_panel/include"
    "-I${XIAOTAI_ROOT}/app/desk_console/include"
    "-I${XIAOTAI_ROOT}/core/desk/include"
    "-I${XIAOTAI_ROOT}/net/include"
    "-I${XIAOTAI_ROOT}/net/api/include"
    "-I${XIAOTAI_ROOT}/core/media/include"
    "-I${XIAOTAI_ROOT}/hal/include"
    "-I${XIAOTAI_ROOT}/core/cloud/include"
    "-I${XIAOTAI_ROOT}/core/identity/include"
    "-I${XIAOTAI_ROOT}/core/live/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/cloud_provider_contract_test.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/live_accel_contract_test.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/live_providers_contract_test.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/live_business_contract_test.c")
add_test(NAME live_providers_contract_c11
         COMMAND ${CMAKE_C_COMPILER} -std=c11 ${live_provider_flags})
add_test(NAME live_providers_contract_cpp17
         COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${live_provider_flags})
add_test(NAME live_providers_contract_cpp20
         COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -x c++ ${live_provider_flags})
set_tests_properties(live_providers_contract_c11 live_providers_contract_cpp17
                     live_providers_contract_cpp20 PROPERTIES LABELS "headers" TIMEOUT 30)

# Every public header compiles as the first include of a C and a C++ unit,
# twice in a row, and all of them together; one executable links them all, so
# a header that defines an object fails as a duplicate symbol.
get_property(built GLOBAL PROPERTY XIAOTAI_HOST_COMPONENTS)
set(generated "${CMAKE_BINARY_DIR}/all_headers")
set(all_c "")
set(all_cxx "")
set(units "")
set(seen "")
set(index 0)
foreach(component IN LISTS built)
    get_property(dir GLOBAL PROPERTY "XIAOTAI_HOST_DIR_${component}")
    file(GLOB_RECURSE headers CONFIGURE_DEPENDS RELATIVE "${dir}/include" "${dir}/include/*.h")
    list(SORT headers)
    foreach(header IN LISTS headers)
        if(header IN_LIST seen)
            message(FATAL_ERROR "Public header ${header} is published twice (second: ${component})")
        endif()
        list(APPEND seen "${header}")
        math(EXPR index "${index} + 1")
        string(MAKE_C_IDENTIFIER "${header}" id)
        set(alone "#include \"${header}\"\n#include \"${header}\"\n")
        file(CONFIGURE OUTPUT "${generated}/first_${index}_${id}.c" CONTENT "${alone}")
        file(CONFIGURE OUTPUT "${generated}/first_${index}_${id}.cc" CONTENT "${alone}")
        list(APPEND units "${generated}/first_${index}_${id}.c" "${generated}/first_${index}_${id}.cc")
        string(APPEND all_c "#include \"${header}\"\n")
        string(APPEND all_cxx "#include \"${header}\"\n")
    endforeach()
endforeach()
file(CONFIGURE OUTPUT "${generated}/all_headers.c" CONTENT "${all_c}int main(void) { return 0; }\n")
file(CONFIGURE OUTPUT "${generated}/all_headers.cc" CONTENT "${all_cxx}")
add_executable(host_all_headers "${generated}/all_headers.c" "${generated}/all_headers.cc" ${units})
target_link_libraries(host_all_headers PRIVATE ${built})
add_test(NAME host_all_headers COMMAND host_all_headers)
set_tests_properties(host_all_headers PROPERTIES TIMEOUT 120 LABELS headers)
xiaotai_host_test(host_assert_enabled
    SOURCES "${CMAKE_CURRENT_LIST_DIR}/assert_enabled_test.c")
xiaotai_host_test(c6_factory_updater_fsm
    SOURCES
        "${CMAKE_CURRENT_LIST_DIR}/c6_factory_updater_fsm_test.c"
        "${XIAOTAI_ROOT}/firmware/esp-idf/common/c6-factory-updater/host/main/upgrade_fsm.c"
    INCLUDE
        "${XIAOTAI_ROOT}/firmware/esp-idf/common/c6-factory-updater/host/main")
xiaotai_host_test(bk_rtc_mutex_guard
    SOURCES
        "${CMAKE_CURRENT_LIST_DIR}/bk_rtc_mutex_guard_test.c"
        "${XIAOTAI_ROOT}/firmware/beken/app/ap/bk_rtc_mutex_guard_core.c"
    INCLUDE
        "${XIAOTAI_ROOT}/firmware/beken/app/ap")
if(UNIX AND NOT APPLE)
    add_test(NAME bk_rtc_mutex_guard_wrap
        COMMAND "${Python3_EXECUTABLE}" "${XIAOTAI_ROOT}/tools/tests/test_bk_rtc_mutex_guard.py")
    set_tests_properties(bk_rtc_mutex_guard_wrap PROPERTIES TIMEOUT 120 LABELS host)
endif()
list(LENGTH seen header_count)
message(STATUS "XiaoTai 3.0 host build: ${built}, ${header_count} public headers")

if(XIAOTAI_HOST_TESTS)
    configure_file(format_ops_contract.c format_ops_contract.cpp COPYONLY)
    set(format_headers xiaotai_port xiaotai_framework xiaotai_hal xiaotai_net xiaotai_rtc xiaotai_media
                       xiaotai_ui_core xiaotai_status_panel xiaotai_desk)
    # The packet audio build has two additional leading live media callbacks.
    foreach(prefix format_ops format_ops_packet)
        xiaotai_host_test(${prefix}_c11 SOURCES format_ops_contract.c INCLUDE_ONLY ${format_headers})
        set_target_properties(${prefix}_c11 PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS OFF)
        foreach(std 17 20)
            xiaotai_host_test(${prefix}_cpp${std} SOURCES "${CMAKE_CURRENT_BINARY_DIR}/format_ops_contract.cpp"
                              INCLUDE_ONLY ${format_headers})
            set_target_properties(${prefix}_cpp${std} PROPERTIES CXX_STANDARD ${std} CXX_EXTENSIONS OFF)
        endforeach()
        set_property(TARGET ${prefix}_c11 ${prefix}_cpp17 ${prefix}_cpp20 APPEND PROPERTY COMPILE_OPTIONS
                     -Wall -Wextra -Werror -pedantic-errors)
    endforeach()
    set_property(TARGET format_ops_packet_c11 format_ops_packet_cpp17 format_ops_packet_cpp20
                 APPEND PROPERTY COMPILE_DEFINITIONS XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
endif()

if(XIAOTAI_HOST_LUA_UI AND XIAOTAI_HOST_TESTS AND XIAOTAI_HOST_SANITIZE)
    xiaotai_host_test(lua_hw_control_replay SOURCES lua_hw_control_replay.c
        "${XIAOTAI_ROOT}/assembly/lua_hw_control.c"
        "${XIAOTAI_ROOT}/app/lua_ui/tests/kit.c"
        "${XIAOTAI_ROOT}/net/api/src/cloud_rtc.c"
        "${XIAOTAI_ROOT}/net/api/src/cloud_rtc_control.c" "${XIAOTAI_ROOT}/net/api/src/cloud_rtc_notifications.c" "${XIAOTAI_ROOT}/net/api/src/cloud_rtc_bridge.c"
        INCLUDE "${XIAOTAI_ROOT}/assembly" "${XIAOTAI_ROOT}/app/lua_ui/tests"
                "${XIAOTAI_ROOT}/net/rtc/include" "${XIAOTAI_ROOT}/net/rtc/tirtc/include"
                "${XIAOTAI_ROOT}/core/media/include"
        LINK xiaotai_lua_ui net_api_features_000000_lib)
    set_target_properties(lua_hw_control_replay PROPERTIES LINKER_LANGUAGE C)
    target_compile_definitions(lua_hw_control_replay PRIVATE XIAOTAI_CLOUD_TIRTC=1
        XIAOTAI_RTC_SEPARATE_BRIDGE=1 XIAOTAI_LIVE_PACKET_AUDIO=1
        XIAOTAI_FEATURE_CALL=0 XIAOTAI_FEATURE_WECHAT=0 XIAOTAI_FEATURE_AI_TALK=0
        XIAOTAI_FEATURE_ROOM=0 XIAOTAI_FEATURE_VIDEO_CALL=0 XIAOTAI_FEATURE_LIVE_VIEW=0)
    target_link_options(lua_hw_control_replay PRIVATE LINKER:--wrap=xiaotai_clock_synced
                        LINKER:--wrap=xiaotai_clock_unix_ms)

    xiaotai_host_test(companion_lua_host
        SOURCES
            companion_lua_host_test.c
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_lua_host.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_lua_ui.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_lua_samples.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_lua_saves.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_lua_at.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_actions.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_contacts.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_ui.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_live.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_video.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_pages_home.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_pages_comms.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_pages_sys.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_pages_room.c"
            "${XIAOTAI_ROOT}/app/companion_ui/src/companion_pages_live_view.c"
        INCLUDE
            "${XIAOTAI_ROOT}/app/companion_ui/include"
            "${XIAOTAI_ROOT}/app/companion_ui/src"
        INCLUDE_ONLY
            xiaotai_status_panel
        LINK
            xiaotai_lua_ui xiaotai_at xiaotai_ui_core
            xiaotai_theme_lcd_kit xiaotai_theme_lcd320 xiaotai_theme_lcd480
            xiaotai_theme_compact xiaotai_theme_dual_eye
            xiaotai_framework xiaotai_port lvgl::lvgl m)
    target_compile_definitions(companion_lua_host PRIVATE
        XIAOTAI_ENABLE_LUA_UI=1
        XIAOTAI_FEATURE_CALL=1 XIAOTAI_FEATURE_WECHAT=1 XIAOTAI_FEATURE_AI_TALK=1
        XIAOTAI_FEATURE_ROOM=1 XIAOTAI_FEATURE_LIVE_VIEW=1 XIAOTAI_FEATURE_VIDEO_CALL=1)
endif()
