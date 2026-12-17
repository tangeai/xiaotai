# SPDX-License-Identifier: MIT
# Cloud business (L2, include/xiaotai/cloud.h): the device profile from
# core/protocol, the contact list into core/contacts, the binding state machine
# over the HTTP API (net/api), and the self-test of the whole flow against the
# API's loopback server. Plain C11: no framework state, no vendor or RTOS
# types, nothing allocated.
set(cloud_sources src/cloud.c)
if(ESP_PLATFORM)
    list(TRANSFORM cloud_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${cloud_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_api xiaotai_contacts xiaotai_json xiaotai_port
                           PRIV_REQUIRES xiaotai_protocol)
    return()
endif()

xiaotai_host_require(xiaotai_api xiaotai_contacts xiaotai_protocol xiaotai_json)
add_library(xiaotai_cloud STATIC ${cloud_sources})
target_include_directories(xiaotai_cloud PUBLIC include)
target_link_libraries(xiaotai_cloud PUBLIC xiaotai_api xiaotai_contacts xiaotai_json PRIVATE xiaotai_protocol)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
