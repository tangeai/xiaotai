# SPDX-License-Identifier: MIT
# Desk sample business (include/xiaotai/desk.h) and its live status
# (include/xiaotai/desk_status.h): plain C on the framework and the call
# module (core/call) and the AI chat (core/ai_chat), driven by protocol frames
# (core/protocol), naming callers from the contacts book (core/contacts), with
# the offline cloud simulator and the PCMA
# bridge of core/media.
include("${CMAKE_CURRENT_LIST_DIR}/../live/CMakeLists.txt")
set(desk_sources src/desk.c src/desk_status.c src/desk_ui.c)
list(TRANSFORM desk_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
list(APPEND desk_sources ${xiaotai_live_sources})
if(XIAOTAI_CLOUD_OTA OR XIAOTAI_HOST_TESTS)
    list(APPEND desk_sources ${xiaotai_live_ota_transfer})
endif()
if(ESP_PLATFORM)
    idf_component_register(SRCS ${desk_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include" "${CMAKE_CURRENT_LIST_DIR}/../live/include"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol xiaotai_contacts xiaotai_media xiaotai_api)
    if(XIAOTAI_CLOUD_OTA)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_DESK_OTA=1)
    endif()
    return()
endif()

xiaotai_host_require(xiaotai_framework xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol xiaotai_contacts xiaotai_media xiaotai_api)
add_library(xiaotai_desk STATIC ${desk_sources})
if(XIAOTAI_CLOUD_OTA OR XIAOTAI_HOST_TESTS)
    target_compile_definitions(xiaotai_desk PRIVATE XIAOTAI_DESK_OTA=1)
endif()
target_include_directories(xiaotai_desk PUBLIC include ../live/include)
target_link_libraries(xiaotai_desk PUBLIC xiaotai_framework xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol xiaotai_contacts xiaotai_media xiaotai_api)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
    add_subdirectory(../live/tests ${CMAKE_CURRENT_BINARY_DIR}/live_tests)
endif()
