# SPDX-License-Identifier: MIT
# Exercise the production component with host libraries. Only the SDK's
# registration and project lookup are stand-ins.
cmake_minimum_required(VERSION 3.16)
project(guide_build C CXX)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
include("${root}/tests/host/xiaotai_host.cmake")
set(XIAOTAI_HOST_TESTS OFF)
set(CMAKE_C_STANDARD 11)
include("${PROJECT_DIR}/generated/xiaotai_3_0.cmake")

if(idf)
    xiaotai_host_require(xiaotai_api xiaotai_contacts xiaotai_framework xiaotai_json
                         xiaotai_desk xiaotai_identity xiaotai_media xiaotai_at)
    foreach(dep xiaotai_desk xiaotai_identity xiaotai_media xiaotai_at)
        add_library(idf::${dep} ALIAS ${dep})
    endforeach()
    set(ESP_PLATFORM ON)
    set(COMPONENT_LIB xiaotai_cloud)
    function(idf_build_get_property out key)
        if(CMAKE_BUILD_EARLY_EXPANSION OR NOT key STREQUAL "PROJECT_DIR")
            message(FATAL_ERROR "invalid project lookup")
        endif()
        set(${out} "${PROJECT_DIR}" PARENT_SCOPE)
    endfunction()
    function(idf_component_register)
        if(NOT CMAKE_BUILD_EARLY_EXPANSION)
            cmake_parse_arguments(arg "" "" "SRCS;INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
            add_library(${COMPONENT_LIB} STATIC ${arg_SRCS})
            target_include_directories(${COMPONENT_LIB} PUBLIC ${arg_INCLUDE_DIRS})
            target_link_libraries(${COMPONENT_LIB} PUBLIC ${arg_REQUIRES} PRIVATE ${arg_PRIV_REQUIRES})
        endif()
    endfunction()
    # Keep the dependencies visible even in the first pass.
    set(CMAKE_BUILD_EARLY_EXPANSION ON)
    add_subdirectory("${root}/core/cloud" early)
    if(TARGET xiaotai_live_start)
        message(FATAL_ERROR "live target created during early expansion")
    endif()
    set(CMAKE_BUILD_EARLY_EXPANSION OFF)
endif()

add_subdirectory("${root}/core/cloud" cloud)
target_compile_options(xiaotai_live_start PRIVATE -O2 -DNDEBUG)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/target.txt" CONTENT
    "$<TARGET_FILE:xiaotai_live_start>\n$<TARGET_PROPERTY:xiaotai_live_start,COMPILE_DEFINITIONS>\n")

# Pull the real composition root from its production archive. No UI stubs
# or console library may satisfy unresolved symbols in this executable.
add_executable(headless_entry EXCLUDE_FROM_ALL headless_entry_test.c)
target_compile_options(headless_entry PRIVATE -Wall -Wextra -Werror -O2 -DNDEBUG)
target_include_directories(headless_entry PRIVATE
    "$<TARGET_PROPERTY:xiaotai_live_start,INCLUDE_DIRECTORIES>" "${root}/hal/include" "${root}/net/include")
add_dependencies(headless_entry xiaotai_live_start)
target_link_libraries(headless_entry PRIVATE "$<TARGET_FILE:xiaotai_live_start>")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/headless.txt"
    CONTENT "$<TARGET_FILE:headless_entry>\n${CMAKE_NM}\n")
