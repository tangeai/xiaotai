# SPDX-License-Identifier: MIT
# Runs the component's CMakeLists.txt with a stub SDK: with external RAM it
# registers, without it stops with a readable reason.
cmake_minimum_required(VERSION 3.16)
set(component "${CMAKE_CURRENT_LIST_DIR}/../CMakeLists.txt")
if(DEFINED RAM)
    set(ESP_PLATFORM 1)
    set(COMPONENT_LIB stub)
    if(RAM)
        set(CONFIG_SPIRAM y)
    endif()
    function(idf_component_register)
        message(STATUS "registered")
    endfunction()
    function(target_compile_definitions)
    endfunction()
    # include() would move CMAKE_CURRENT_LIST_DIR correctly and return() ends only that file
    include("${component}")
    return()
endif()
foreach(ram 1 0)
    execute_process(COMMAND "${CMAKE_COMMAND}" -DRAM=${ram} -P "${CMAKE_CURRENT_LIST_FILE}"
                    RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(ram AND (NOT code EQUAL 0 OR NOT out MATCHES "registered"))
        message(FATAL_ERROR "with external RAM the component must register: ${code} ${out}${err}")
    elseif(NOT ram AND (code EQUAL 0 OR out MATCHES "registered" OR NOT err MATCHES "needs external RAM"))
        message(FATAL_ERROR "without external RAM the component must be refused: ${code} ${out}${err}")
    endif()
endforeach()
