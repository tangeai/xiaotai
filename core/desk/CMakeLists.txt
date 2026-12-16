# SPDX-License-Identifier: MIT
# Desk sample business (include/xiaotai/desk.h): plain C on the framework.
if(ESP_PLATFORM)
    idf_component_register(SRCS "${CMAKE_CURRENT_LIST_DIR}/src/desk.c"
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_framework)
    return()
endif()

xiaotai_host_require(xiaotai_framework)
add_library(xiaotai_desk STATIC src/desk.c)
target_include_directories(xiaotai_desk PUBLIC include)
target_link_libraries(xiaotai_desk PUBLIC xiaotai_framework)
