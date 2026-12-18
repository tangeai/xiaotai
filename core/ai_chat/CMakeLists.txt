# SPDX-License-Identifier: MIT
# AI chat (L2, include/xiaotai/ai_chat.h): the conversation's states, its audio
# lease (the framework activity "ai"), subtitles and emotions as framework
# events, and the interaction fallback chosen from the product's needs; the AI
# service's conversation protocol (include/xiaotai/ai_wire.h) on the common
# JSON library. Plain C11 on the framework and port headers.
set(ai_chat_sources src/ai_chat.c src/ai_wire.c)
if(ESP_PLATFORM)
    list(TRANSFORM ai_chat_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${ai_chat_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_json)
    return()
endif()

xiaotai_host_require(xiaotai_framework xiaotai_json)
add_library(xiaotai_ai_chat STATIC ${ai_chat_sources})
target_include_directories(xiaotai_ai_chat PUBLIC include)
target_link_libraries(xiaotai_ai_chat PUBLIC xiaotai_framework xiaotai_json)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
