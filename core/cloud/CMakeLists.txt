# SPDX-License-Identifier: MIT
# First binding uses the cloud service and verified identity storage.
option(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM
       "Require local physical key/touch confirmation during first binding" OFF)
set(cloud_sources src/cloud.c src/desk_ui_selftest.c src/first_bind.c src/live_binding.c)
set(live_sources assembly/live_start.c assembly/live_services.c station/live_station.c assembly/online.c assembly/online_worker.c
                 assembly/binding.c assembly/contact_sync.c assembly/factory_reset.c)
list(TRANSFORM live_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")

get_filename_component(live_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(live_entry "${live_root}/assembly/live_start.c")
list(APPEND live_sources "${live_entry}")
# Only the composition root consumes provider declarations.
function(xiaotai_live_entry_headers)
    set_property(SOURCE "${live_entry}" APPEND PROPERTY INCLUDE_DIRECTORIES
        "${live_root}/hal/include" "${live_root}/net/include"
        "${live_root}/app/status_panel/include" "${live_root}/app/desk_console/include")
endfunction()
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    xiaotai_live_entry_headers()
    include("${CMAKE_CURRENT_LIST_DIR}/assembly/local_guide.cmake")
endif()

# The composition root consumes one implementation of ui_live.h. A
# missing selection retains the existing panel and console applications.
function(xiaotai_live_product target generated)
    xiaotai_target_local_guide(${target} "${generated}")
    set(config "${generated}/xiaotai_product_config.h")
    set(policy "${generated}/xiaotai_product_policy_gen.h")
    set(headless "")
    if(generated AND EXISTS "${config}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${config}")
        file(STRINGS "${config}" headless REGEX "^#define XIAOTAI_PRODUCT_INTERACTION +\"headless-key\"$")
    endif()
    if(headless OR (ESP_PLATFORM AND EXISTS "${policy}"))
        configure_file("${policy}" "${CMAKE_CURRENT_BINARY_DIR}/policy/xiaotai_selected_policy.h" COPYONLY)
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/policy" "${generated}")
    endif()
    if(NOT headless)
        return()
    endif()
    set(keys "${live_root}/app/headless_key")
    set(sources "${keys}/headless_key.c" "${keys}/live_app.c" "${live_root}/app/ui_core/src/key_gesture.c")
    target_sources(${target} PRIVATE ${sources})
    target_compile_definitions(${target} PRIVATE XIAOTAI_LIVE_HEADLESS_KEY=1)
    set_property(SOURCE ${sources} APPEND PROPERTY INCLUDE_DIRECTORIES
        "${live_root}/app/status_panel/include" "${live_root}/app/ui_core/include")
endfunction()

function(xiaotai_live_clock_config target)
    target_compile_definitions(${target} PRIVATE ${core_feature_definitions})
    foreach(key XIAOTAI_LIVE_NTP_PRIMARY XIAOTAI_LIVE_NTP_SECONDARY)
        if(DEFINED ${key})
            string(LENGTH "${${key}}" _clock_length)
            if(_clock_length EQUAL 0)
                message(FATAL_ERROR "${key} must not be empty")
            endif()
            target_compile_definitions(${target} PRIVATE "${key}=\"${${key}}\"")
        endif()
    endforeach()
    # An explicit empty timezone selects UTC.
    if(DEFINED XIAOTAI_LIVE_TIMEZONE)
        target_compile_definitions(${target} PRIVATE "XIAOTAI_LIVE_TIMEZONE=\"${XIAOTAI_LIVE_TIMEZONE}\"")
    endif()
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/../live/features.cmake")
if(ESP_PLATFORM)
    list(TRANSFORM cloud_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${cloud_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_api xiaotai_contacts xiaotai_json xiaotai_port xiaotai_framework
                           PRIV_REQUIRES xiaotai_protocol xiaotai_desk xiaotai_at)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${core_feature_definitions})
    endif()
    if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
    endif()
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND TARGET idf::xiaotai_desk AND TARGET idf::xiaotai_identity AND TARGET idf::xiaotai_media AND TARGET idf::xiaotai_at)
        add_library(xiaotai_live_start STATIC ${live_sources})
        xiaotai_live_clock_config(xiaotai_live_start)
        idf_build_get_property(policy_project PROJECT_DIR)
        xiaotai_live_product(xiaotai_live_start "${policy_project}/generated")
        target_include_directories(xiaotai_live_start
            PUBLIC "${CMAKE_CURRENT_LIST_DIR}/assembly"
            PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src")
        target_link_libraries(xiaotai_live_start PUBLIC ${COMPONENT_LIB} idf::xiaotai_desk idf::xiaotai_identity idf::xiaotai_media idf::xiaotai_at)
        if(DEFINED XIAOTAI_BOARD_ID AND NOT "${XIAOTAI_BOARD_ID}" STREQUAL "")
            target_compile_definitions(xiaotai_live_start PRIVATE "XIAOTAI_BOARD_ID=\"${XIAOTAI_BOARD_ID}\"")
        endif()
        if(DEFINED XIAOTAI_PROFILE_MODEL AND NOT "${XIAOTAI_PROFILE_MODEL}" STREQUAL "")
            target_compile_definitions(xiaotai_live_start PRIVATE "XIAOTAI_PROFILE_MODEL=\"${XIAOTAI_PROFILE_MODEL}\"")
        endif()
        if(XIAOTAI_CLOUD_OTA AND XIAOTAI_OTA_DEVICE_ORIGIN AND XIAOTAI_BOARD_ID
           AND XIAOTAI_FIRMWARE_BUILD MATCHES "^[1-9][0-9]*$" AND TARGET idf::xiaotai_hal)
            target_compile_definitions(xiaotai_live_start PRIVATE XIAOTAI_LIVE_OTA_BUILD=${XIAOTAI_FIRMWARE_BUILD})
            target_link_libraries(xiaotai_live_start PRIVATE idf::xiaotai_hal)
        endif()
        if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
            target_compile_definitions(xiaotai_live_start PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
        endif()
        # Set by the project's generated/xiaotai_3_0.cmake for a board whose firmware
        # before 3.0 stored its binding as one record (board.json migration.legacy_storage).
        if(XIAOTAI_LEGACY_IDENTITY_SPACE)
            target_compile_definitions(xiaotai_live_start PRIVATE
                "XIAOTAI_LIVE_LEGACY_IDENTITY_SPACE=\"${XIAOTAI_LEGACY_IDENTITY_SPACE}\""
                "XIAOTAI_LIVE_LEGACY_FINGERPRINT=${XIAOTAI_LEGACY_IDENTITY_FINGERPRINT}"
                "XIAOTAI_LIVE_LEGACY_CLIENT_PREFIX=\"${XIAOTAI_LEGACY_IDENTITY_CLIENT_PREFIX}\"")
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
target_compile_definitions(xiaotai_cloud PRIVATE ${core_feature_definitions})
target_include_directories(xiaotai_cloud PUBLIC include)
target_link_libraries(xiaotai_cloud PUBLIC xiaotai_api xiaotai_contacts xiaotai_json xiaotai_framework PRIVATE xiaotai_protocol xiaotai_desk)
if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
    target_compile_definitions(xiaotai_cloud PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
endif()

add_library(xiaotai_live_start STATIC ${live_sources})
xiaotai_live_clock_config(xiaotai_live_start)
# The parent may supply a generated product directory. No implicit selection.
xiaotai_live_product(xiaotai_live_start "${XIAOTAI_GENERATED_DIR}")
target_include_directories(xiaotai_live_start PUBLIC assembly PRIVATE src)
target_link_libraries(xiaotai_live_start PUBLIC xiaotai_cloud xiaotai_desk xiaotai_identity xiaotai_media xiaotai_framework xiaotai_at)
if(DEFINED XIAOTAI_BOARD_ID AND NOT "${XIAOTAI_BOARD_ID}" STREQUAL "")
    target_compile_definitions(xiaotai_live_start PRIVATE "XIAOTAI_BOARD_ID=\"${XIAOTAI_BOARD_ID}\"")
endif()
if(DEFINED XIAOTAI_PROFILE_MODEL AND NOT "${XIAOTAI_PROFILE_MODEL}" STREQUAL "")
    target_compile_definitions(xiaotai_live_start PRIVATE "XIAOTAI_PROFILE_MODEL=\"${XIAOTAI_PROFILE_MODEL}\"")
endif()
if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
    target_compile_definitions(xiaotai_live_start PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
endif()
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
