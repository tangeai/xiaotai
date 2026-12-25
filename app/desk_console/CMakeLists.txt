# SPDX-License-Identifier: MIT
# Text front end and boot self-test of the desk sample (include/xiaotai/desk_console.h).
if(ESP_PLATFORM)
    idf_component_register(SRCS "${CMAKE_CURRENT_LIST_DIR}/src/desk_console.c"
                                "${CMAKE_CURRENT_LIST_DIR}/src/live_commands.c"
                                "${CMAKE_CURRENT_LIST_DIR}/assembly/live_console_app.c"
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_at xiaotai_eventlog xiaotai_call
                                    xiaotai_ai_chat xiaotai_intercom xiaotai_desk xiaotai_bridge xiaotai_contacts
                                    xiaotai_cloud)
    return()
endif()

# Compiled without a header of the business: desk, bridge and cloud only define
# what xiaotai/desk_ui_contract.h and xiaotai/ui_contract.h declare, at link time.
xiaotai_host_require(xiaotai_framework xiaotai_port xiaotai_at xiaotai_eventlog xiaotai_desk xiaotai_bridge xiaotai_cloud)
add_library(xiaotai_desk_console STATIC src/desk_console.c src/live_commands.c assembly/live_console_app.c)
target_include_directories(xiaotai_desk_console PUBLIC include PRIVATE src)
target_link_libraries(xiaotai_desk_console PUBLIC xiaotai_framework xiaotai_port xiaotai_at xiaotai_eventlog
                      INTERFACE $<LINK_ONLY:xiaotai_desk> $<LINK_ONLY:xiaotai_bridge> $<LINK_ONLY:xiaotai_cloud>)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()

# The desktop application (xiaotai/app_start.h) of the Linux and Windows
# samples. Its own target: only a program that has a main() links it.
xiaotai_host_require(xiaotai_bridge)
add_library(xiaotai_desk_app STATIC assembly/desk_app.c)
target_link_libraries(xiaotai_desk_app PUBLIC xiaotai_framework PRIVATE xiaotai_desk_console xiaotai_desk_assembly)
