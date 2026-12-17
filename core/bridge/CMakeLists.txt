# SPDX-License-Identifier: MIT
# Signalling bridge (L2, include/xiaotai/bridge.h): protocol frames from the
# presence connection's frame topic to the desk (core/call, core/ai_chat,
# core/contacts), and the desk's replies and the device profile back to the
# product's send function. Follows presence (net/signaling) by event name.
# Plain C11 on the framework; no vendor or RTOS types.
set(bridge_sources src/bridge.c)
if(ESP_PLATFORM)
    list(TRANSFORM bridge_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${bridge_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_desk xiaotai_protocol)
    return()
endif()

xiaotai_host_require(xiaotai_framework xiaotai_desk xiaotai_protocol)
add_library(xiaotai_bridge STATIC ${bridge_sources})
target_include_directories(xiaotai_bridge PUBLIC include)
target_link_libraries(xiaotai_bridge PUBLIC xiaotai_framework xiaotai_desk xiaotai_protocol)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
