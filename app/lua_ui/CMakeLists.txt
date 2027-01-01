# SPDX-License-Identifier: MIT
# Lua UI runtime (include/xiaotai/lua_ui.h) and the C/Lua page switcher
# (include/xiaotai/ui_switch.h) on LVGL 9. The Lua core is shared with the 2.x
# product and is not modified: only lapi..lzio and lauxlib, no standard library.
get_filename_component(lua_ui_repo "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(lua_ui_core_dir "${lua_ui_repo}/product/third_party/lua")
include("${lua_ui_core_dir}/core.cmake")
set(lua_ui_sources src/lua_ui.c src/node.c src/node_style.c src/node_anim.c src/contract.c src/keys.c src/focus.c src/lib.c src/shape.c src/ui_switch.c)
list(TRANSFORM lua_ui_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
# C recursion of the core, in effect how deep a source may nest: 450 bytes of
# stack each on the ESP32-S3. Nested pages need more than the 24 of the 2.x app.
# A multiple of 10, or the core has nothing left to report the overflow with.
set(lua_ui_core_definitions LUAI_MAXCCALLS=40)

if(ESP_PLATFORM)
    # NFR-02: no external RAM, no Lua pages. The product generator refuses this
    # first; this stops a hand-written project. Kconfig is not loaded during
    # the early expansion pass.
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT CONFIG_SPIRAM)
        message(FATAL_ERROR "xiaotai_lua_ui needs external RAM (PSRAM). Use the C pages on this board.")
    endif()
    idf_component_register(SRCS ${lua_ui_sources} ${xiaotai_lua_core}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src" "${lua_ui_core_dir}"
                           REQUIRES xiaotai_port xiaotai_framework lvgl)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${lua_ui_core_definitions})
    return()
endif()

# Host build: the pinned LVGL 9.5.0 and its configuration are those of
# xiaotai_ui_core. Without XIAOTAI_HOST_LVGL9 there is nothing to draw with.
xiaotai_host_require(xiaotai_port xiaotai_framework xiaotai_ui_core)
if(NOT TARGET lvgl::lvgl)
    message(STATUS "SKIPPED xiaotai_lua_ui: XIAOTAI_HOST_LVGL9 is not set")
    add_library(xiaotai_lua_ui INTERFACE)
    return()
endif()
add_library(xiaotai_lua_ui STATIC ${lua_ui_sources} ${xiaotai_lua_core})
set_source_files_properties(${xiaotai_lua_core} PROPERTIES COMPILE_OPTIONS -w)
target_include_directories(xiaotai_lua_ui PUBLIC include PRIVATE src "${lua_ui_core_dir}")
target_compile_definitions(xiaotai_lua_ui PRIVATE ${lua_ui_core_definitions})
target_link_libraries(xiaotai_lua_ui PUBLIC xiaotai_framework lvgl::lvgl PRIVATE xiaotai_port m)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
