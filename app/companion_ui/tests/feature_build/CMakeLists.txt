# SPDX-License-Identifier: MIT
# Exercise the IDF component source selection with a host C compiler.
cmake_minimum_required(VERSION 3.22)
project(companion_features C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(MSVC)
    add_compile_options(/utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        # The portable OS declarations use GNU noreturn attributes.
        add_compile_options(/experimental:c11atomics "/FI${CMAKE_CURRENT_SOURCE_DIR}/msvc_attributes.h")
    endif()
endif()
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(ESP_PLATFORM ON)
set(COMPONENT_LIB companion)

function(idf_build_get_property out property)
    set(${out} "${CMAKE_BINARY_DIR}" PARENT_SCOPE)
endfunction()

function(idf_component_register)
    cmake_parse_arguments(IDF "" "" "SRCS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    file(WRITE "${CMAKE_BINARY_DIR}/private_deps.txt" "${IDF_PRIV_REQUIRES}")
    file(WRITE "${CMAKE_BINARY_DIR}/private_includes.txt" "${IDF_PRIV_INCLUDE_DIRS}")
    add_library(companion STATIC ${IDF_SRCS})
    target_include_directories(companion PRIVATE ${IDF_INCLUDE_DIRS} ${IDF_PRIV_INCLUDE_DIRS}
        "${root}/common/framework/include" "${root}/port/include" "${root}/port/host/include"
        "${root}/app/ui_core/include" "${root}/app/status_panel/include"
        "${root}/app/ui_themes/lcd_kit/include"
        "${root}/app/ui_themes/lcd320/include" "${root}/app/ui_themes/lcd480/include")
endfunction()

include("${root}/app/companion_ui/CMakeLists.txt")
get_target_property(standard companion C_STANDARD)
if(NOT standard STREQUAL "11")
    message(FATAL_ERROR "Expected C11, got ${standard}")
endif()
file(GENERATE OUTPUT sources.txt CONTENT "$<TARGET_PROPERTY:companion,SOURCES>")
file(GENERATE OUTPUT definitions.txt CONTENT "$<TARGET_GENEX_EVAL:companion,$<TARGET_PROPERTY:companion,COMPILE_DEFINITIONS>>")

# The fixture may stage only the feature flags. Catch stale definitions even
# when the compiler supports checking includes before opening them.
get_target_property(policy_defs companion COMPILE_DEFINITIONS)
list(FILTER policy_defs INCLUDE REGEX "^XIAOTAI_BRANDING_POLICY_HEADER=")
set(policy_header "${CMAKE_BINARY_DIR}/generated/xiaotai_product_policy_gen.h")
if(EXISTS "${policy_header}")
    if(NOT policy_defs STREQUAL "XIAOTAI_BRANDING_POLICY_HEADER=\"${policy_header}\"")
        message(FATAL_ERROR "Expected the staged product policy, got ${policy_defs}")
    endif()
elseif(policy_defs)
    message(FATAL_ERROR "Unexpected policy definition without a staged header: ${policy_defs}")
endif()
