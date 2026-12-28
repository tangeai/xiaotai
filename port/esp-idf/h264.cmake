# SPDX-License-Identifier: MIT
# Keep native include roots, definitions and forced headers off mqtt.c and HAL.
function(xiaotai_attach_h264 port source sdk)
    add_library(xiaotai_h264_backend STATIC "${source}")
    target_include_directories(xiaotai_h264_backend PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../include"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../common"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/include")
    target_link_libraries(xiaotai_h264_backend PRIVATE ${sdk} ${ARGN})
    target_link_libraries(${port} PRIVATE xiaotai_h264_backend)
endfunction()
