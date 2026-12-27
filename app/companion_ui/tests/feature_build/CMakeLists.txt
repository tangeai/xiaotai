# SPDX-License-Identifier: MIT
# Exercise the IDF component source selection with a host C compiler.
cmake_minimum_required(VERSION 3.22)
project(companion_features C)
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(ESP_PLATFORM ON)
set(COMPONENT_LIB companion)

function(idf_build_get_property out property)
    set(${out} "${CMAKE_BINARY_DIR}" PARENT_SCOPE)
endfunction()

function(idf_component_register)
    cmake_parse_arguments(IDF "" "" "SRCS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    add_library(companion STATIC ${IDF_SRCS})
    target_include_directories(companion PRIVATE ${IDF_INCLUDE_DIRS} ${IDF_PRIV_INCLUDE_DIRS}
        "${root}/common/framework/include" "${root}/port/include" "${root}/port/host/include"
        "${root}/app/ui_core/include" "${root}/app/status_panel/include"
        "${root}/app/ui_themes/lcd_kit/include"
        "${root}/app/ui_themes/lcd320/include" "${root}/app/ui_themes/lcd480/include")
endfunction()

include("${root}/app/companion_ui/CMakeLists.txt")
file(GENERATE OUTPUT sources.txt CONTENT "$<TARGET_PROPERTY:companion,SOURCES>")
file(GENERATE OUTPUT definitions.txt CONTENT "$<TARGET_GENEX_EVAL:companion,$<TARGET_PROPERTY:companion,COMPILE_DEFINITIONS>>")
