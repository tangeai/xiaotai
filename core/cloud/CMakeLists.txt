# SPDX-License-Identifier: MIT
# First binding uses the cloud service and verified identity storage.
option(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM
       "Require local physical key/touch confirmation during first binding" OFF)
set(cloud_sources src/cloud.c src/desk_ui_selftest.c src/first_bind.c src/live_binding.c)
if(ESP_PLATFORM)
    list(TRANSFORM cloud_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${cloud_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_api xiaotai_contacts xiaotai_json xiaotai_port xiaotai_framework
                           PRIV_REQUIRES xiaotai_protocol xiaotai_desk)
    if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
    endif()
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND TARGET idf::xiaotai_desk AND TARGET idf::xiaotai_identity AND TARGET idf::xiaotai_media)
        add_library(xiaotai_live_start STATIC "${CMAKE_CURRENT_LIST_DIR}/assembly/live_start.c")
        target_include_directories(xiaotai_live_start
            PUBLIC "${CMAKE_CURRENT_LIST_DIR}/assembly"
            PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src"
                    "${CMAKE_CURRENT_LIST_DIR}/../desk/src"
                    "${CMAKE_CURRENT_LIST_DIR}/../identity/src")
        target_link_libraries(xiaotai_live_start PUBLIC ${COMPONENT_LIB} idf::xiaotai_desk idf::xiaotai_identity idf::xiaotai_media)
        if(TARGET idf::xiaotai_at)
            target_link_libraries(xiaotai_live_start PUBLIC idf::xiaotai_at)
        endif()
        if(DEFINED XIAOTAI_BOARD_ID AND NOT "${XIAOTAI_BOARD_ID}" STREQUAL "")
            target_compile_definitions(xiaotai_live_start PRIVATE "XIAOTAI_BOARD_ID=\"${XIAOTAI_BOARD_ID}\"")
        endif()
        if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
            target_compile_definitions(xiaotai_live_start PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
        endif()
    endif()
    return()
endif()

# Generic builds supply these targets from the parent project.
if(COMMAND xiaotai_host_require)
    xiaotai_host_require(xiaotai_api xiaotai_contacts xiaotai_protocol xiaotai_json xiaotai_framework xiaotai_desk)
    xiaotai_host_require(xiaotai_identity xiaotai_media xiaotai_at)
endif()
add_library(xiaotai_cloud STATIC ${cloud_sources})
target_include_directories(xiaotai_cloud PUBLIC include)
target_link_libraries(xiaotai_cloud PUBLIC xiaotai_api xiaotai_contacts xiaotai_json xiaotai_framework PRIVATE xiaotai_protocol xiaotai_desk)
if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
    target_compile_definitions(xiaotai_cloud PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
endif()

add_library(xiaotai_live_start STATIC assembly/live_start.c)
target_include_directories(xiaotai_live_start PUBLIC assembly PRIVATE src ../desk/src ../identity/src)
target_link_libraries(xiaotai_live_start PUBLIC xiaotai_cloud xiaotai_desk xiaotai_identity xiaotai_media xiaotai_framework xiaotai_at)
if(DEFINED XIAOTAI_BOARD_ID AND NOT "${XIAOTAI_BOARD_ID}" STREQUAL "")
    target_compile_definitions(xiaotai_live_start PRIVATE "XIAOTAI_BOARD_ID=\"${XIAOTAI_BOARD_ID}\"")
endif()
if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
    target_compile_definitions(xiaotai_live_start PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
endif()
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
