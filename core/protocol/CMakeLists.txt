# SPDX-License-Identifier: MIT
# Protocol frames (L2, include/xiaotai/protocol.h): call signalling, the AI
# service's sentence captions with their ten emotion words, and the device
# profile, parsed from and written to JSON with the JSON library. Plain C11:
# no framework state, no vendor or RTOS types, nothing allocated.
set(protocol_sources src/protocol.c)
if(ESP_PLATFORM)
    list(TRANSFORM protocol_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${protocol_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_json xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_json)
add_library(xiaotai_protocol STATIC ${protocol_sources})
target_include_directories(xiaotai_protocol PUBLIC include)
target_link_libraries(xiaotai_protocol PUBLIC xiaotai_json)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
