# SPDX-License-Identifier: MIT
# Layer-1 companion_ui contract and end-to-end 4-resolution pixel & concurrency tests.
if(XIAOTAI_HOST_SANITIZE)
    # Reject direct and transitive dependencies on the frozen assembly header.
    set(companion_isolation "${CMAKE_CURRENT_BINARY_DIR}/header-isolation")
    file(WRITE "${companion_isolation}/xiaotai/live_assembly.h"
        "#error \"companion_ui.h must not include live_assembly.h\"\n")
    set(companion_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${companion_isolation}"
        "-I${XIAOTAI_ROOT}/app/companion_ui/include"
        "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "-I${XIAOTAI_ROOT}/port/host/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/companion_ui_contract_test.c")
    add_test(NAME app_companion_ui_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${companion_contract_flags})
    add_test(NAME app_companion_ui_headers_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${companion_contract_flags})
    add_test(NAME app_companion_ui_headers_cpp20
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -x c++ ${companion_contract_flags})
    set_tests_properties(app_companion_ui_headers_c11 app_companion_ui_headers_cpp17
                         app_companion_ui_headers_cpp20 PROPERTIES LABELS "companion_ui" TIMEOUT 30)
endif()

if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(companion_render_context
        SOURCES render_context_test.c ../src/render_context.c
        INCLUDE ../src INCLUDE_ONLY xiaotai_framework LINK xiaotai_port)
    target_link_options(companion_render_context PRIVATE LINKER:--wrap=xiaotai_mem_alloc)

    # The controller uses only by-value snapshots and the renderer callbacks.
    # This test also runs where no host graphics library is installed.
    xiaotai_host_require(xiaotai_json)
    set(config "${CMAKE_CURRENT_BINARY_DIR}/control-fixture")
    file(MAKE_DIRECTORY "${config}")
    file(WRITE "${config}/xiaotai_product_config.h"
        "#define XIAOTAI_PRODUCT_HOME \"test\"\n#define XIAOTAI_PRODUCT_NEEDS_MASK 0\n")
    xiaotai_host_test(companion_local_controls
        SOURCES "${XIAOTAI_ROOT}/tests/host/terminal/control_replay.c"
                ../large/src/console.c ../large/src/entry.c ../large/src/foreground.c
                ../src/render_context.c
        INCLUDE ../src ../large/src "${config}" "${XIAOTAI_ROOT}/app/status_panel/include" INCLUDE_ONLY xiaotai_framework
        LINK xiaotai_port xiaotai_json)
endif()

option(XIAOTAI_HOST_COMPANION_LARGE "Replay the large panel with the pinned LVGL 9.5 source and fonts" OFF)
if(XIAOTAI_HOST_COMPANION_LARGE)
    if(NOT UNIX OR CMAKE_CROSSCOMPILING OR NOT TARGET lvgl)
        message(FATAL_ERROR "Large-panel replay requires a Unix host and XIAOTAI_HOST_LVGL9")
    endif()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    get_target_property(LVGL lvgl SOURCE_DIR)
    set(XT_ROOT "${XIAOTAI_ROOT}")
    set(UI "${XT_ROOT}/app/companion_ui/large")
    include("${UI}/renderer.cmake")
    xiaotai_host_test(companion_large_panel
        SOURCES "${XT_ROOT}/tests/host/terminal/panel_replay.c"
                ../src/render_context.c ../src/companion_actions.c
                ../large/src/app_ui.c ../large/src/ui_caption.c
                ../large/src/ui_expression.c ../large/src/ui_platform.c
        INCLUDE ../src ../large/src "${font_dir}" INCLUDE_ONLY xiaotai_framework
        LINK xt_fonts xiaotai_port m TIMEOUT 180)
    add_dependencies(companion_large_panel xt_fonts)
    if(APPLE)
        # The Linux provisioning backend is stubbed in this touch replay.
        target_compile_definitions(companion_large_panel PRIVATE EKEYREJECTED=EACCES ESHUTDOWN=ECANCELED)
    endif()
    target_link_options(companion_large_panel PRIVATE LINKER:--wrap=time
        LINKER:--wrap=localtime_r LINKER:--wrap=ui_platform_millis)
endif()

set(companion_e2e_links
    xiaotai_companion_ui xiaotai_desk xiaotai_ui_core
    xiaotai_theme_mono128 xiaotai_status_panel xiaotai_framework xiaotai_port)
if(TARGET lvgl::lvgl)
    list(APPEND companion_e2e_links
         xiaotai_theme_lcd_kit xiaotai_theme_lcd320 xiaotai_theme_lcd480 xiaotai_theme_compact lvgl::lvgl m)
endif()

xiaotai_host_test(companion_ui_e2e
    SOURCES companion_ui_e2e_test.c
    LINK ${companion_e2e_links}
    INCLUDE ../src "${XIAOTAI_ROOT}/core/live/src")

function(configure_companion_live_test target)
    if(APPLE)
        # The native host wrapper redirects references at the C link step.
        set_property(TARGET ${target} PROPERTY LINKER_LANGUAGE C)
    elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        return()
    endif()

    # Observe the actual tables handed to the engine and drive owner ticks
    # deterministically without a background pointer reader draining the ring.
    target_compile_definitions(${target} PRIVATE COMPANION_WRAP_INPUT=1)
    if(TARGET lvgl::lvgl)
        target_compile_definitions(${target} PRIVATE TEST_COMPANION_START=1)
        foreach(fn xiaotai_engine_ui_init xiaotai_engine_theme_lcd320_init xiaotai_engine_theme_lcd480_init xiaotai_engine_ui_start)
            target_link_options(${target} PRIVATE "LINKER:--wrap=${fn}")
        endforeach()
        target_sources(${target} PRIVATE ../src/companion_start.c)
    endif()
    foreach(fn xiaotai_ui_surface_register xiaotai_timer_start xiaotai_framework_active
               xiaotai_companion_ui_poll_keys xiaotai_ui_video_set xiaotai_ui_video_clear)
        target_link_options(${target} PRIVATE "LINKER:--wrap=${fn}")
    endforeach()
endfunction()

# Keep test names literal for static discovery by pre_pr_check.py.
xiaotai_host_test(companion_live SOURCES companion_live_test.c LINK ${companion_e2e_links})
configure_companion_live_test(companion_live)
if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND TARGET lvgl::lvgl)
    xiaotai_host_test(companion_live_lcd320 SOURCES companion_live_test.c LINK ${companion_e2e_links})
    configure_companion_live_test(companion_live_lcd320)
    target_compile_definitions(companion_live_lcd320 PRIVATE TEST_SMALL_DISPLAY=1)
endif()

xiaotai_host_test(companion_interaction
    SOURCES companion_interaction_test.c ../src/companion_ui.c ../src/companion_actions.c
            ../src/companion_pages_home.c ../src/companion_pages_sys.c ../src/companion_live.c
    INCLUDE ../src
    LINK ${companion_e2e_links})
target_compile_definitions(companion_interaction PRIVATE
    xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post
    xiaotai_ui_ota_snapshot=fixture_ota xiaotai_ui_room_member=fixture_member
    xiaotai_timer_start=fixture_timer xiaotai_time_us=fixture_clock
    xiaotai_mem_calloc=fixture_calloc xiaotai_ui_surface_register=fixture_surface
    xiaotai_ui_contact=fixture_device xiaotai_ui_wechat_contact=fixture_wechat)

# Link the reduced implementation directly, without the full companion archive.
set(trimmed_sources ${companion_ui_sources})
list(REMOVE_ITEM trimmed_sources src/companion_pages_room.c src/companion_pages_live_view.c)
list(TRANSFORM trimmed_sources PREPEND "../")
set(direct_page_links ${companion_e2e_links})
list(REMOVE_ITEM direct_page_links xiaotai_companion_ui)
xiaotai_host_test(companion_trimmed
    SOURCES companion_trimmed_test.c ${trimmed_sources}
    INCLUDE ../src ../include LINK ${direct_page_links})
target_compile_definitions(companion_trimmed PRIVATE
    COMP_HAS_ROOM=0 COMP_HAS_LIVE_VIEW=0 COMP_HAS_WECHAT=0 COMP_HAS_VIDEO_CALL=0
    xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post
    xiaotai_ui_recent_call=fixture_recent)

if(TARGET lvgl::lvgl)
    xiaotai_host_test(companion_room_page
        SOURCES room_page_test.c ../large/src/panel_state.c ../src/companion_actions.c
        INCLUDE ../large/src ../src LINK ${companion_e2e_links})
    target_compile_definitions(companion_room_page PRIVATE
        xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post)

    xiaotai_host_test(companion_theme_selection
        SOURCES theme_selection_test.c ../src/companion_start.c
        INCLUDE ../src
        LINK ${companion_e2e_links})
endif()

if(TARGET lvgl::lvgl)
    # The manual display lives with ui_core. Replace only the contract source
    # and the periodic owner timer, keeping real pages, input and video.
    set(replay_pages ${companion_ui_sources})
    list(TRANSFORM replay_pages PREPEND "../")
    xiaotai_host_test(lcd480_companion
        SOURCES "${XIAOTAI_ROOT}/app/ui_core/tests/lcd480_companion_test.c" ${replay_pages}
        INCLUDE ../include LINK ${direct_page_links})
    target_compile_definitions(lcd480_companion PRIVATE
        xiaotai_ui_snapshot=replay_snapshot xiaotai_ui_post=replay_post
        xiaotai_timer_start=replay_timer xiaotai_ui_room_member=replay_member
        xiaotai_ui_settings_view=replay_settings xiaotai_ui_wechat_contact=replay_peer)
endif()
