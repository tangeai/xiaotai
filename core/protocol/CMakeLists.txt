# SPDX-License-Identifier: MIT
set(protocol_sources src/protocol.c)
if(ESP_PLATFORM)
    list(TRANSFORM protocol_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${protocol_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_api xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_api)
add_library(xiaotai_protocol STATIC ${protocol_sources})
target_include_directories(xiaotai_protocol PUBLIC include)
target_link_libraries(xiaotai_protocol PUBLIC xiaotai_api)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
