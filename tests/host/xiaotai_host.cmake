# SPDX-License-Identifier: MIT
# Host build helpers for the 3.0 tree (port/ and common/), included once by
# tests/host/CMakeLists.txt. Component CMakeLists.txt keep the same calls as in
# the ESP-IDF SDK, so a module moves without editing its build:
#
#   xiaotai_host_require(<component>...)
#       Adds each component unless its target exists. Components are the
#       directories listed in XIAOTAI_HOST_COMPONENT_DIRS (name=path).
#
#   xiaotai_host_test(<name> SOURCES <file>... [LINK <target>...]
#                     [INCLUDE_ONLY <component>...] [INCLUDE <dir>...]
#                     [TIMEOUT <s>] [STACK])
#       One test executable with warnings as errors and, in the default pass,
#       ASan and UBSan; registered with CTest, labelled with its component.
#       STACK tests run only in the unsanitized pass (-DXIAOTAI_HOST_SANITIZE=OFF)
#       and are listed in host-stack-tests.txt.
include_guard(GLOBAL)

get_filename_component(XIAOTAI_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(XIAOTAI_HOST_COMPONENT_DIRS
    xiaotai_port=port
    xiaotai_framework=common/framework
    xiaotai_json=common/json
    xiaotai_eventlog=common/eventlog
    xiaotai_at=common/at
    xiaotai_hal=hal
    xiaotai_net=net
    xiaotai_discovery=net/discovery
    xiaotai_api=net/api
    xiaotai_signaling=net/signaling
    xiaotai_rtc=net/rtc
    xiaotai_identity=core/identity
    xiaotai_media=core/media
    xiaotai_call=core/call
    xiaotai_ai_chat=core/ai_chat
    xiaotai_intercom=core/intercom
    xiaotai_protocol=core/protocol
    xiaotai_contacts=core/contacts
    xiaotai_cloud=core/cloud
    xiaotai_bridge=core/bridge
    xiaotai_desk=core/desk
    xiaotai_desk_console=app/desk_console
    xiaotai_ui_core=app/ui_core
    xiaotai_theme_lcd_kit=app/ui_themes/lcd_kit
    xiaotai_theme_lcd320=app/ui_themes/lcd320
    xiaotai_theme_lcd480=app/ui_themes/lcd480
    xiaotai_theme_compact=app/ui_themes/compact
    xiaotai_status_panel=app/status_panel
    xiaotai_companion_ui=app/companion_ui
    xiaotai_lua_ui=app/lua_ui)
set(_XIAOTAI_HOST_STACK_DIR "${CMAKE_CURRENT_LIST_DIR}/support")

option(XIAOTAI_HOST_SANITIZE "Instrument all host code with ASan and UBSan" ON)
set(XIAOTAI_HOST_COMPILE_OPTIONS -Wall -Wextra -Werror -fno-omit-frame-pointer)
set(XIAOTAI_HOST_LINK_OPTIONS "")
if(XIAOTAI_HOST_SANITIZE)
    if(APPLE)
        # Keep instrumented critical sections short on Darwin. Leave stack
        # measurement builds at their original optimization level.
        list(APPEND XIAOTAI_HOST_COMPILE_OPTIONS -O1)
    endif()
    list(APPEND XIAOTAI_HOST_COMPILE_OPTIONS -fsanitize=address,undefined)
    list(APPEND XIAOTAI_HOST_LINK_OPTIONS -fsanitize=address,undefined)
endif()

function(xiaotai_host_component_dir out component)
    set(dir "")
    foreach(entry IN LISTS XIAOTAI_HOST_COMPONENT_DIRS)
        string(REPLACE "=" ";" pair "${entry}")
        list(GET pair 0 name)
        if(name STREQUAL component)
            list(GET pair 1 path)
            set(dir "${XIAOTAI_ROOT}/${path}")
        endif()
    endforeach()
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

function(xiaotai_host_components out)
    set(names "")
    foreach(entry IN LISTS XIAOTAI_HOST_COMPONENT_DIRS)
        string(REPLACE "=" ";" pair "${entry}")
        list(GET pair 0 name)
        if(name STREQUAL "xiaotai_lua_ui")
            continue()
        endif()
        list(APPEND names "${name}")
    endforeach()
    set(${out} "${names}" PARENT_SCOPE)
endfunction()

function(xiaotai_host_require)
    foreach(component IN LISTS ARGN)
        if(TARGET "${component}")
            continue()
        endif()
        get_property(visiting GLOBAL PROPERTY XIAOTAI_HOST_VISITING)
        if(component IN_LIST visiting)
            string(REPLACE ";" " -> " chain "${visiting}")
            message(FATAL_ERROR "Component dependency cycle: ${chain} -> ${component}")
        endif()
        xiaotai_host_component_dir(dir "${component}")
        if(NOT dir OR NOT EXISTS "${dir}/CMakeLists.txt")
            message(FATAL_ERROR "No 3.0 component ${component} (required from ${CMAKE_CURRENT_SOURCE_DIR})")
        endif()
        set_property(GLOBAL APPEND PROPERTY XIAOTAI_HOST_VISITING "${component}")
        file(RELATIVE_PATH binary "${XIAOTAI_ROOT}" "${dir}")
        add_subdirectory("${dir}" "${CMAKE_BINARY_DIR}/components/${binary}")
        if(NOT TARGET "${component}")
            message(FATAL_ERROR "${dir}/CMakeLists.txt defines no host target named ${component}")
        endif()
        get_property(visiting GLOBAL PROPERTY XIAOTAI_HOST_VISITING)
        list(REMOVE_ITEM visiting "${component}")
        set_property(GLOBAL PROPERTY XIAOTAI_HOST_VISITING "${visiting}")
        set_property(GLOBAL APPEND PROPERTY XIAOTAI_HOST_COMPONENTS "${component}")
        set_property(GLOBAL PROPERTY "XIAOTAI_HOST_DIR_${component}" "${dir}")
    endforeach()
endfunction()

function(_xiaotai_host_interface_includes out)
    set(queue ${ARGN})
    set(seen "")
    set(dirs "")
    while(queue)
        list(POP_FRONT queue item)
        if(item IN_LIST seen OR NOT TARGET "${item}")
            continue()
        endif()
        list(APPEND seen "${item}")
        get_target_property(include_dirs "${item}" INTERFACE_INCLUDE_DIRECTORIES)
        if(include_dirs)
            list(APPEND dirs ${include_dirs})
        endif()
        get_target_property(libraries "${item}" INTERFACE_LINK_LIBRARIES)
        if(libraries)
            list(APPEND queue ${libraries})
        endif()
    endwhile()
    list(REMOVE_DUPLICATES dirs)
    set(${out} "${dirs}" PARENT_SCOPE)
endfunction()

function(xiaotai_host_test name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "STACK" "TIMEOUT" "SOURCES;LINK;INCLUDE_ONLY;INCLUDE")
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_SOURCES)
        message(FATAL_ERROR "xiaotai_host_test(${name}): unexpected arguments ${ARGN}")
    endif()
    if(TARGET "${name}")
        message(FATAL_ERROR "xiaotai_host_test(${name}): the name is already taken")
    endif()
    if(NOT arg_TIMEOUT)
        set(arg_TIMEOUT 120)
    endif()
    if(arg_STACK)
        file(APPEND "${CMAKE_BINARY_DIR}/host-stack-tests.txt" "${name}\n")
    endif()
    if((XIAOTAI_HOST_SANITIZE AND arg_STACK) OR (NOT XIAOTAI_HOST_SANITIZE AND NOT arg_STACK))
        # Keep a target for the test's own options, but neither build nor register it.
        add_executable("${name}" EXCLUDE_FROM_ALL ${arg_SOURCES})
        return()
    endif()

    add_executable("${name}" ${arg_SOURCES})
    target_include_directories("${name}" PRIVATE "${_XIAOTAI_HOST_STACK_DIR}")
    if(arg_STACK)
        target_sources("${name}" PRIVATE "${_XIAOTAI_HOST_STACK_DIR}/host_stack.c")
    endif()
    # Keep assert() active in host test executables under Release/-DNDEBUG
    # without leaking -UNDEBUG into production library targets.
    target_compile_options("${name}" PRIVATE ${XIAOTAI_HOST_COMPILE_OPTIONS} -UNDEBUG)
    target_link_options("${name}" PRIVATE ${XIAOTAI_HOST_LINK_OPTIONS})
    get_property(visiting GLOBAL PROPERTY XIAOTAI_HOST_VISITING)
    foreach(item IN LISTS arg_LINK arg_INCLUDE_ONLY)
        if(NOT TARGET "${item}" AND NOT item IN_LIST visiting)
            xiaotai_host_component_dir(dir "${item}")
            if(dir)
                xiaotai_host_require("${item}")
            endif()
        endif()
    endforeach()
    if(arg_LINK)
        target_link_libraries("${name}" PRIVATE ${arg_LINK})
    endif()
    if(arg_INCLUDE_ONLY)
        _xiaotai_host_interface_includes(dirs ${arg_INCLUDE_ONLY})
        target_include_directories("${name}" PRIVATE ${dirs})
    endif()
    if(arg_INCLUDE)
        target_include_directories("${name}" PRIVATE ${arg_INCLUDE})
    endif()
    get_filename_component(label "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
    if(label STREQUAL "tests")
        get_filename_component(parent "${CMAKE_CURRENT_SOURCE_DIR}" DIRECTORY)
        get_filename_component(label "${parent}" NAME)
    endif()
    if(arg_STACK)
        list(APPEND label stack)
    endif()
    add_test(NAME "${name}" COMMAND "${name}")
    set_tests_properties("${name}" PROPERTIES TIMEOUT "${arg_TIMEOUT}" LABELS "${label}")
    # These tests race real worker threads against short deadlines. Isolate
    # their processes on Darwin while keeping all in-test concurrency.
    if(APPLE AND name MATCHES "^(desk_live_business|port_beken_net)$")
        set_tests_properties("${name}" PROPERTIES RUN_SERIAL TRUE)
    endif()
endfunction()
