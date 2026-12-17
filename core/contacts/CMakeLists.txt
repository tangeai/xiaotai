# SPDX-License-Identifier: MIT
# Contacts (L2, include/xiaotai/contacts.h): a book of device and WeChat
# contacts over the caller's storage, read from the service's list with the
# JSON library, filtered by source, looked up by id, dial number or name.
# Plain C11: no framework state, no vendor or RTOS types, nothing allocated.
set(contacts_sources src/contacts.c)
if(ESP_PLATFORM)
    list(TRANSFORM contacts_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${contacts_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_json xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_json)
add_library(xiaotai_contacts STATIC ${contacts_sources})
target_include_directories(xiaotai_contacts PUBLIC include)
target_link_libraries(xiaotai_contacts PUBLIC xiaotai_json)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
