# SPDX-License-Identifier: MIT
# Layer-1 companion_ui contract and end-to-end 4-resolution pixel & concurrency tests.
if(XIAOTAI_HOST_SANITIZE)
    set(companion_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/app/companion_ui/include"
        "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "-I${XIAOTAI_ROOT}/port/host/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/companion_ui_contract_test.c")
    add_test(NAME app_companion_ui_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${companion_contract_flags})
    set_tests_properties(app_companion_ui_headers_c11 PROPERTIES LABELS "companion_ui" TIMEOUT 30)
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
    INCLUDE "${XIAOTAI_ROOT}/core/desk/src")

function(configure_companion_live_test target theme)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        return()
    endif()

    # Observe the actual tables handed to the engine and drive owner ticks
    # deterministically without a background pointer reader draining the ring.
    target_compile_definitions(${target} PRIVATE COMPANION_WRAP_INPUT=1)
    if(TARGET lvgl::lvgl)
        target_compile_definitions(${target} PRIVATE TEST_COMPANION_START=1)
        target_include_directories(${target} PRIVATE "${XIAOTAI_ROOT}/firmware/esp-idf/common/xiaotai_esp_app/include")
        foreach(fn xiaotai_engine_ui_init xiaotai_engine_theme_${theme}_init xiaotai_engine_ui_start)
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
configure_companion_live_test(companion_live lcd480)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET lvgl::lvgl)
    xiaotai_host_test(companion_live_lcd320 SOURCES companion_live_test.c LINK ${companion_e2e_links})
    configure_companion_live_test(companion_live_lcd320 lcd320)
    target_compile_definitions(companion_live_lcd320 PRIVATE COMPANION_LCD320=1)
endif()
