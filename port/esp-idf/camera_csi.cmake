# SPDX-License-Identifier: MIT
# Keep esp_video's transitive include paths and compile options off the
# port component (in particular mqtt.c) and all HAL consumers.
function(xiaotai_attach_csi port backend)
    set(src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    add_library(${backend} STATIC "${src}/camera_idf.c" "${src}/camera_csi.c"
                "${src}/../common/camera_csi.c")
    target_include_directories(${backend} PRIVATE "${src}/../include" "${src}/../common" "${src}/include")
    target_compile_definitions(${backend} PRIVATE BUS_CAMERA_CSI=1 BUS_CSI_QUEUE=1)
    target_link_libraries(${backend} PRIVATE ${ARGN})
    target_link_libraries(${port} PRIVATE ${backend})
endfunction()
