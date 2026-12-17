# SPDX-License-Identifier: MIT
# Desk sample business (include/xiaotai/desk.h) and its live status
# (include/xiaotai/desk_status.h): plain C on the framework.
set(desk_sources src/desk.c src/desk_status.c)
if(ESP_PLATFORM)
    list(TRANSFORM desk_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${desk_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_framework xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_framework)
add_library(xiaotai_desk STATIC ${desk_sources})
target_include_directories(xiaotai_desk PUBLIC include)
target_link_libraries(xiaotai_desk PUBLIC xiaotai_framework)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
