# SPDX-License-Identifier: MIT
# Call (L2, include/xiaotai/call.h): one voice call at a time over the cloud
# service, holding the framework's "call" activity as the audio lease,
# with phone-like call waiting while another session holds the audio. Plain
# C11 on the framework and net/api; follows the presence event of
# net/signaling by name.
set(call_sources src/call.c src/cloud_link.c src/cloud_sim.c)
include("${CMAKE_CURRENT_LIST_DIR}/../live/features.cmake")
if(ESP_PLATFORM)
    list(TRANSFORM call_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${call_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_api xiaotai_media)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${core_feature_definitions})
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_CALL_CLOUD_LINK=1)
    return()
endif()

xiaotai_host_require(xiaotai_framework xiaotai_api xiaotai_media)
add_library(xiaotai_call STATIC ${call_sources})
target_compile_definitions(xiaotai_call PRIVATE ${core_feature_definitions})
target_compile_definitions(xiaotai_call PRIVATE XIAOTAI_CALL_CLOUD_LINK=1)
target_include_directories(xiaotai_call PUBLIC include)
target_link_libraries(xiaotai_call PUBLIC xiaotai_framework xiaotai_api xiaotai_media)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
