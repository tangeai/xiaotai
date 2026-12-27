# SPDX-License-Identifier: MIT
set(contacts_sources src/contacts.c)
if(ESP_PLATFORM)
    list(TRANSFORM contacts_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${contacts_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_json xiaotai_api xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_json xiaotai_api)
add_library(xiaotai_contacts STATIC ${contacts_sources})
target_include_directories(xiaotai_contacts PUBLIC include)
target_link_libraries(xiaotai_contacts PUBLIC xiaotai_json xiaotai_api)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
