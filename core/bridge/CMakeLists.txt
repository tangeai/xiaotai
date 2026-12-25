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

# The desk business as one unit for a desktop front end (xiaotai/desk_assembly.h).
# Its own target, so a board that links the bridge does not carry it.
xiaotai_host_require(xiaotai_call xiaotai_ai_chat xiaotai_intercom)
add_library(xiaotai_desk_assembly STATIC assembly/desk_assembly.c)
target_link_libraries(xiaotai_desk_assembly PUBLIC xiaotai_framework PRIVATE xiaotai_bridge xiaotai_desk xiaotai_call
                      xiaotai_ai_chat xiaotai_intercom)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
