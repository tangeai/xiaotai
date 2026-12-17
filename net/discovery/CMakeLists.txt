# SPDX-License-Identifier: MIT
# Service discovery and endpoint configuration (L3, include/xiaotai/discovery.h):
# address admission as deployed firmware applied it, the discovery URL from a
# built-in URL or an override base, the discovery document, and one GET
# through the port's HTTP client. Plain C11 on the port and the common JSON
# reader; nothing differs between platforms.
set(discovery_sources src/endpoint_url.c src/discovery.c)
if(ESP_PLATFORM)
    list(TRANSFORM discovery_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${discovery_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port xiaotai_json)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_json)
add_library(xiaotai_discovery STATIC ${discovery_sources})
target_include_directories(xiaotai_discovery PUBLIC include)
target_link_libraries(xiaotai_discovery PUBLIC xiaotai_port xiaotai_json)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
