# SPDX-License-Identifier: MIT
# Signaling and presence (L3): the streaming envelope classifier
# (include/xiaotai/signal_scan.h) and device presence over the port's MQTT
# client (include/xiaotai/presence.h), which reports online, offline,
# heartbeat and signal events to L2 through the framework's event queue.
# Plain C11 on the port, the common JSON limits and the framework; nothing
# differs between platforms.
set(signaling_sources src/signal_scan.c src/presence.c)
if(ESP_PLATFORM)
    list(TRANSFORM signaling_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${signaling_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port xiaotai_json xiaotai_framework)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_json xiaotai_framework)
add_library(xiaotai_signaling STATIC ${signaling_sources})
target_include_directories(xiaotai_signaling PUBLIC include)
target_link_libraries(xiaotai_signaling PUBLIC xiaotai_port xiaotai_json xiaotai_framework)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
