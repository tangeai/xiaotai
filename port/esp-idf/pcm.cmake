# SPDX-License-Identifier: MIT
# Keep the SDK's include roots, definitions and forced headers off MQTT and HAL.
set(pcm_sources "${CMAKE_CURRENT_LIST_DIR}/pcm_idf.c" "${CMAKE_CURRENT_LIST_DIR}/pcm_device.c")
if(IDF_TARGET STREQUAL "esp32s3" AND NOT CONFIG_FREERTOS_UNICORE)
    list(APPEND pcm_sources "${CMAKE_CURRENT_LIST_DIR}/fpu_runner.c")
endif()
function(xiaotai_attach_pcm_stream backend)
    set(dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    # pcm_query and pcm_duplex reference each other. Archive them together
    # so a single pass over the IDF link line can resolve both directions.
    # Compile the portable stream separately, without the device SDK flags.
    add_library(xiaotai_pcm_stream OBJECT "${dir}/../common/pcm_stream.c")
    target_include_directories(xiaotai_pcm_stream PRIVATE "${dir}/../include")
    target_sources(${backend} PRIVATE $<TARGET_OBJECTS:xiaotai_pcm_stream>)
    target_include_directories(${backend} PRIVATE "${dir}/../include" "${dir}/../common" "${dir}/include")
endfunction()
