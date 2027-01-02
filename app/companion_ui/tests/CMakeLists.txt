# SPDX-License-Identifier: MIT
# Layer-1 companion_ui contract and end-to-end pixel & concurrency tests.
if(XIAOTAI_HOST_SANITIZE)
    set(companion_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only -H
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
                         app_companion_ui_headers_cpp20 PROPERTIES LABELS "companion_ui" TIMEOUT 30
                         FAIL_REGULAR_EXPRESSION "/xiaotai/[^/ ]+_assembly[.]h")
endif()

if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(companion_render_context
        SOURCES render_context_test.c ../src/render_context.c
        INCLUDE ../src INCLUDE_ONLY xiaotai_framework LINK xiaotai_port)
endif()

if(UNIX AND NOT CMAKE_CROSSCOMPILING)
    # The controller uses only by-value snapshots and the renderer callbacks.
    # This test also runs where no host graphics library is installed.
    xiaotai_host_require(xiaotai_json)
    xiaotai_host_test(companion_local_controls
        SOURCES "${XIAOTAI_ROOT}/tests/host/terminal/control_replay.c"
                ../terminal/console.c ../terminal/entry.c ../terminal/foreground.c
                ../src/render_context.c
        INCLUDE ../src ../terminal ../terminal/launcher "${XIAOTAI_ROOT}/app/status_panel/include"
        INCLUDE_ONLY xiaotai_framework
        LINK xiaotai_port xiaotai_json)
    target_compile_definitions(companion_local_controls PRIVATE XT_TERMINAL_NEEDS=0)
endif()

option(XIAOTAI_HOST_COMPANION_LARGE "Require the terminal LVGL replay" OFF)
if(XIAOTAI_HOST_COMPANION_LARGE AND NOT TARGET lvgl::lvgl)
    message(FATAL_ERROR "Terminal replay requires XIAOTAI_HOST_LVGL9")
endif()

# Existing full-product replays inspect private call state and require all six features.
# Keep them intact even in a reduced build. The configured test below uses the product flags.
set(replay_features "")
set(reduced_product OFF)
foreach(feature IN LISTS ui_feature_names)
    list(APPEND replay_features XIAOTAI_FEATURE_${feature}=1)
    if(NOT "${XIAOTAI_FEATURE_${feature}}")
        set(reduced_product ON)
    endif()
endforeach()
set(replay_ui xiaotai_companion_ui)
if(reduced_product)
    set(replay_ui companion_full_fixture)
    list(TRANSFORM companion_ui_sources PREPEND "../" OUTPUT_VARIABLE replay_sources)
    add_library(companion_full_fixture STATIC ${replay_sources})
    target_include_directories(companion_full_fixture PUBLIC ../include)
    target_link_libraries(companion_full_fixture PRIVATE
        xiaotai_framework xiaotai_port xiaotai_ui_core xiaotai_status_panel)
endif()

set(companion_e2e_links
    ${replay_ui} xiaotai_desk xiaotai_ui_core
    xiaotai_status_panel xiaotai_framework xiaotai_port)
set(theme_fixtures "${XIAOTAI_ROOT}/app/ui_themes/tests")
if(TARGET lvgl::lvgl)
    list(APPEND companion_e2e_links
         xiaotai_theme_lcd_kit xiaotai_theme_lcd320 xiaotai_theme_lcd480 xiaotai_theme_compact
         xiaotai_theme_dual_eye lvgl::lvgl m)
endif()

xiaotai_host_test(companion_ui_e2e
    SOURCES companion_ui_e2e_test.c
    LINK ${companion_e2e_links}
    INCLUDE ../src "${XIAOTAI_ROOT}/core/live/src" "${theme_fixtures}")

if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND TARGET lvgl::lvgl)
    target_compile_definitions(companion_ui_e2e PRIVATE TEST_BIND_TICK=1)
    target_link_options(companion_ui_e2e PRIVATE LINKER:--wrap=xiaotai_view_show)
    set_property(TARGET companion_ui_e2e PROPERTY LINKER_LANGUAGE C)
endif()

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
        foreach(fn xiaotai_engine_ui_init xiaotai_engine_theme_lcd320_init xiaotai_engine_theme_lcd480_init
                   xiaotai_engine_theme_compact_init xiaotai_engine_ui_start)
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
if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    xiaotai_host_test(companion_video_retry SOURCES video_retry_test.c INCLUDE ../src LINK ${companion_e2e_links})
    set_property(TARGET companion_video_retry PROPERTY LINKER_LANGUAGE C)
    foreach(fn xiaotai_time_us xiaotai_framework_active xiaotai_timer_start xiaotai_ui_snapshot
               xiaotai_companion_ui_sync xiaotai_ui_video_set xiaotai_ui_video_clear xiaotai_ui_video_try_present)
        target_link_options(companion_video_retry PRIVATE "LINKER:--wrap=${fn}")
    endforeach()
endif()
if((APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND TARGET lvgl::lvgl)
    xiaotai_host_test(companion_live_lcd320 SOURCES companion_live_test.c LINK ${companion_e2e_links})
    configure_companion_live_test(companion_live_lcd320)
    target_compile_definitions(companion_live_lcd320 PRIVATE TEST_SMALL_DISPLAY=1)
endif()

xiaotai_host_test(companion_interaction
    SOURCES companion_interaction_test.c ../src/companion_ui.c ../src/companion_actions.c ../src/companion_contacts.c
            ../src/companion_pages_home.c ../src/companion_pages_sys.c ../src/companion_live.c
    INCLUDE ../src
    LINK ${companion_e2e_links})
target_compile_definitions(companion_interaction PRIVATE
    XIAOTAI_BRANDING_POLICY_HEADER="${CMAKE_CURRENT_SOURCE_DIR}/branding_fixture.h"
    xiaotai_ui_set_tz_offset_min=fixture_timezone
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
list(REMOVE_ITEM direct_page_links ${replay_ui})
xiaotai_host_test(companion_trimmed
    SOURCES companion_trimmed_test.c ${trimmed_sources}
    INCLUDE ../src ../include LINK ${direct_page_links})
target_compile_definitions(companion_trimmed PRIVATE
    XIAOTAI_FEATURE_CALL=1 XIAOTAI_FEATURE_AI_TALK=1 XIAOTAI_FEATURE_ROOM=0
    XIAOTAI_FEATURE_LIVE_VIEW=0 XIAOTAI_FEATURE_WECHAT=0 XIAOTAI_FEATURE_VIDEO_CALL=0
    xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post
    xiaotai_ui_recent_call=fixture_recent)

if(TARGET lvgl::lvgl)
    xiaotai_host_test(companion_room_page
        SOURCES room_page_test.c ../terminal/snapshot.c ../terminal/panel_state.c
                ../src/companion_actions.c
        INCLUDE ../src ../terminal LINK ${companion_e2e_links})
    target_compile_definitions(companion_room_page PRIVATE
        xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post
        xiaotai_ui_network_view=fixture_network xiaotai_ui_wifi_view=fixture_wifi)
endif()

xiaotai_host_test(companion_theme_selection
    SOURCES theme_selection_test.c ../src/companion_start.c
    INCLUDE ../src "${theme_fixtures}"
    LINK ${companion_e2e_links})

if(TARGET lvgl::lvgl)
    # The manual display lives with ui_core. Replace only the contract source
    # and the periodic owner timer, keeping real pages, input and video.
    set(replay_pages ${companion_ui_sources})
    list(TRANSFORM replay_pages PREPEND "../")
    xiaotai_host_test(companion_dual_eye
        SOURCES dual_eye_test.c ../src/companion_start.c ${replay_pages}
        INCLUDE ../include LINK ${direct_page_links})
    target_compile_definitions(companion_dual_eye PRIVATE
        xiaotai_ui_snapshot=replay_snapshot xiaotai_ui_post=replay_post xiaotai_timer_start=replay_timer)

    # Compile without any LCD headers or archives. The full replay above
    # still checks coexistence with all the default themes.
    set(pruned_links xiaotai_desk xiaotai_ui_core xiaotai_status_panel xiaotai_framework xiaotai_port)
    set(no_lcd XIAOTAI_UI_THEME_LCD320=0 XIAOTAI_UI_THEME_LCD480=0 XIAOTAI_UI_THEME_COMPACT=0)
    xiaotai_host_test(companion_dual_eye_only
        SOURCES dual_eye_test.c ../src/companion_start.c ${replay_pages}
        INCLUDE ../include LINK ${pruned_links} xiaotai_theme_dual_eye)
    target_compile_definitions(companion_dual_eye_only PRIVATE ${no_lcd} XIAOTAI_UI_THEME_DUAL_EYE=1
        xiaotai_ui_snapshot=replay_snapshot xiaotai_ui_post=replay_post xiaotai_timer_start=replay_timer)

    xiaotai_host_test(companion_no_themes
        SOURCES theme_selection_test.c ../src/companion_start.c ${replay_pages}
        INCLUDE ../include LINK ${pruned_links})
    target_compile_definitions(companion_no_themes PRIVATE ${no_lcd} XIAOTAI_UI_THEME_DUAL_EYE=0
        TEST_NO_THEMES=1)
    set_target_properties(companion_dual_eye_only companion_no_themes PROPERTIES C_EXTENSIONS OFF)

    xiaotai_host_test(lcd480_companion
        SOURCES "${XIAOTAI_ROOT}/app/ui_core/tests/lcd480_companion_test.c" ../src/companion_start.c ${replay_pages}
        INCLUDE ../include LINK ${direct_page_links})
    target_compile_definitions(lcd480_companion PRIVATE
        XIAOTAI_BRANDING_POLICY_HEADER="${CMAKE_CURRENT_SOURCE_DIR}/branding_fixture.h"
        xiaotai_ui_snapshot=replay_snapshot xiaotai_ui_post=replay_post
        xiaotai_timer_start=replay_timer xiaotai_ui_room_member=replay_member
        xiaotai_ui_settings_view=replay_settings xiaotai_ui_wechat_contact=replay_peer)

    xiaotai_host_test(companion_large_panel
        SOURCES "${XIAOTAI_ROOT}/tests/host/terminal/square_replay.c"
                square_contact_fixture.c ../terminal/entry.c ../terminal/projector.c ../src/render_context.c
        INCLUDE ../src
        LINK xiaotai_ui_core xiaotai_theme_lcd480 xiaotai_framework xiaotai_port
        INCLUDE_ONLY xiaotai_status_panel xiaotai_companion_ui)
    target_sources(companion_large_panel PRIVATE ${replay_pages})
    target_compile_definitions(companion_large_panel PRIVATE XT_TERMINAL_NEEDS=0)
endif()

xiaotai_host_test(companion_contacts
    SOURCES companion_contacts_test.c ../src/companion_ui.c ../src/companion_actions.c ../src/companion_contacts.c
            ../src/companion_pages_comms.c ../src/companion_live.c
    INCLUDE ../src "${theme_fixtures}" LINK ${companion_e2e_links})
target_compile_definitions(companion_contacts PRIVATE
    xiaotai_timer_start=fixture_timer
    xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post
    xiaotai_ui_contact=fixture_device xiaotai_ui_wechat_contact=fixture_wechat
    xiaotai_ui_contact_id=fixture_id xiaotai_ui_find_contact=fixture_find
    xiaotai_ui_recent_call=fixture_recent)

# Replay the real product overrides, including when the library itself has no manifest.
foreach(target companion_interaction companion_contacts companion_ui_e2e lcd480_companion)
    if(TARGET ${target})
        target_sources(${target} PRIVATE ../../ui_core/src/key_gesture.c)
        ui_key_policy(${target} "${XIAOTAI_ROOT}/firmware/linux/xiaotai-linux-sample/generated")
    endif()
endforeach()

get_property(replay_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS replay_targets)
    if(NOT target STREQUAL "companion_trimmed")
        target_compile_definitions(${target} PRIVATE ${replay_features})
    endif()
endforeach()

# Compile the actual projectors in isolation so a full archive cannot fill missing symbols.
list(TRANSFORM companion_ui_sources PREPEND "../" OUTPUT_VARIABLE feature_sources)
list(APPEND feature_sources companion_features_test.c)
xiaotai_host_test(companion_features_111111 SOURCES ${feature_sources}
    INCLUDE ../src ../include LINK ${direct_page_links})
xiaotai_host_test(companion_features_001000 SOURCES ${feature_sources}
    INCLUDE ../src ../include LINK ${direct_page_links})
xiaotai_host_test(companion_features_111100 SOURCES ${feature_sources}
    INCLUDE ../src ../include LINK ${direct_page_links})
xiaotai_host_test(companion_features_100010 SOURCES ${feature_sources}
    INCLUDE ../src ../include LINK ${direct_page_links})
xiaotai_host_test(companion_features_configured SOURCES ${feature_sources}
    INCLUDE ../src ../include LINK ${direct_page_links})
target_compile_definitions(companion_features_configured PRIVATE ${ui_features})
foreach(bits 111111 001000 111100 100010)
    set(index 0)
    foreach(feature IN LISTS ui_feature_names)
        string(SUBSTRING "${bits}" ${index} 1 value)
        target_compile_definitions(companion_features_${bits} PRIVATE XIAOTAI_FEATURE_${feature}=${value})
        math(EXPR index "${index}+1")
    endforeach()
endforeach()
foreach(bits configured 111111 001000 111100 100010)
    target_compile_definitions(companion_features_${bits} PRIVATE
        xiaotai_ui_contact=fixture_device xiaotai_ui_wechat_contact=fixture_wechat
        xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post)
    set_property(TARGET companion_features_${bits} PROPERTY C_EXTENSIONS OFF)
endforeach()
