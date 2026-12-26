# SPDX-License-Identifier: MIT
# Intercom (L2, include/xiaotai/intercom.h): a multi-person push-to-talk room
# as a framework module: members, the floor, its audio lease (the framework
# activity "room", shared with core/call and core/ai_chat) and its events
# through a fixed outbox. Plain C11 on the framework and port headers.
set(intercom_sources src/intercom.c)
if(ESP_PLATFORM)
    list(TRANSFORM intercom_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${intercom_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           "${CMAKE_CURRENT_LIST_DIR}/../../net/rtc/include"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_api xiaotai_call xiaotai_media)
    return()
endif()

xiaotai_host_require(xiaotai_framework xiaotai_api xiaotai_call xiaotai_media)
add_library(xiaotai_intercom STATIC ${intercom_sources})
target_include_directories(xiaotai_intercom PUBLIC include ../../net/rtc/include) # legacy public config types until PR-3
target_link_libraries(xiaotai_intercom PUBLIC xiaotai_framework xiaotai_api xiaotai_call xiaotai_media)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
