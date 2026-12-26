# SPDX-License-Identifier: MIT
# Desk sample business (include/xiaotai/desk.h) and its live status
# (include/xiaotai/desk_status.h): plain C on the framework and the call
# module (core/call) and the AI chat (core/ai_chat), driven by protocol frames
# (core/protocol), naming callers from the contacts book (core/contacts), with
# the loopback RTC backend of net/rtc and the PCMA
# bridge of core/media.
set(desk_sources
    src/desk.c src/desk_status.c src/live_business.c src/live_diagnostics.c src/live_ota.c
    src/live_session.c src/live_session_view.c src/live_session_call.c src/live_session_busy.c
    src/live_session_room.c src/live_session_ai.c src/live_session_pending.c src/desk_ui.c)
if(XIAOTAI_CLOUD_OTA OR XIAOTAI_HOST_TESTS)
    list(APPEND desk_sources src/live_ota_transfer.c)
endif()
if(ESP_PLATFORM)
    list(TRANSFORM desk_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${desk_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol xiaotai_contacts xiaotai_media xiaotai_rtc xiaotai_api)
    if(XIAOTAI_CLOUD_OTA)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_DESK_OTA=1)
    endif()
    return()
endif()

xiaotai_host_require(xiaotai_framework xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol xiaotai_contacts xiaotai_media xiaotai_rtc xiaotai_api)
add_library(xiaotai_desk STATIC ${desk_sources})
if(XIAOTAI_CLOUD_OTA OR XIAOTAI_HOST_TESTS)
    target_compile_definitions(xiaotai_desk PRIVATE XIAOTAI_DESK_OTA=1)
endif()
target_include_directories(xiaotai_desk PUBLIC include)
target_link_libraries(xiaotai_desk PUBLIC xiaotai_framework xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol xiaotai_contacts xiaotai_media xiaotai_rtc xiaotai_api)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
