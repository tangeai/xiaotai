# SPDX-License-Identifier: MIT
# Compile the same standalone units as both M33 audits, without linking a backend.
if(XIAOTAI_HOST_SANITIZE)
    set(contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/core/desk/include" "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_contract_test.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/../src/live_business_contract_test.c")
    add_test(NAME core_ui_contract_c11 COMMAND ${CMAKE_C_COMPILER} -std=c11 ${contract_flags})
    add_test(NAME core_ui_contract_cpp17 COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${contract_flags})
    set(desk_ui_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/desk_ui_contract_test.c")
    add_test(NAME core_desk_ui_contract_c11 COMMAND ${CMAKE_C_COMPILER} -std=c11 ${desk_ui_flags})
    add_test(NAME core_desk_ui_contract_cpp17 COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${desk_ui_flags})
endif()

xiaotai_host_test(desk_status SOURCES desk_status_test.c LINK xiaotai_desk)
if(TEST desk_status)
    set_tests_properties(desk_status PROPERTIES TIMEOUT 30)
endif()

xiaotai_host_test(desk_ui SOURCES desk_ui_test.c LINK xiaotai_desk TIMEOUT 30)

xiaotai_host_test(desk_ota_transfer SOURCES live_ota_transfer_test.c ../src/live_ota_transfer.c
    INCLUDE ../src INCLUDE_ONLY xiaotai_framework xiaotai_api xiaotai_port TIMEOUT 30)
if(TEST desk_ota_transfer)
    target_compile_definitions(desk_ota_transfer PRIVATE XIAOTAI_DESK_OTA=1)
    target_link_options(desk_ota_transfer PRIVATE LINKER:--wrap=xiaotai_cloud_ota_download
        LINKER:--wrap=xiaotai_delay_ms LINKER:--wrap=xiaotai_time_us)
endif()

foreach(case actions maintenance)
    xiaotai_host_test(desk_ota_${case} SOURCES live_ota_${case}_test.c INCLUDE ../src
        LINK xiaotai_desk xiaotai_hal TIMEOUT 30)
    if(TEST desk_ota_${case})
        target_link_options(desk_ota_${case} PRIVATE LINKER:--wrap=xiaotai_cloud_ota_query
            LINKER:--wrap=xiaotai_cloud_ota_download LINKER:--wrap=xiaotai_cloud_ota_cancel)
    endif()
endforeach()
if(TEST desk_ota_actions)
    target_link_options(desk_ota_actions PRIVATE LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_task_create)
endif()
if(TEST desk_ota_maintenance)
    target_link_options(desk_ota_maintenance PRIVATE LINKER:--wrap=xiaotai_restart_request)
endif()

set(live_business_sources ../../call/tests/cloud_stub.c live_business_test.c view_devices.c ../../media/tests/camera_fixture.c)
set(live_business_wraps LINKER:--wrap=xiaotai_board_selected LINKER:--wrap=xiaotai_lease_request LINKER:--wrap=xiaotai_lease_confirm_return LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_task_create LINKER:--wrap=xiaotai_mem_has_external)
xiaotai_host_test(desk_live_business SOURCES ${live_business_sources} LINK xiaotai_desk xiaotai_hal INCLUDE ../src)
if(TEST desk_live_business)
    add_test(NAME desk_live_business_call_http COMMAND desk_live_business call_http)
    set_tests_properties(desk_live_business_call_http PROPERTIES LABELS desk TIMEOUT 30)
    add_test(NAME desk_live_business_busy COMMAND desk_live_business busy)
    set_tests_properties(desk_live_business_busy PROPERTIES LABELS desk TIMEOUT 30)
endif()

# The contacts capacity case on the business built as for a board without
# external RAM (core/desk/Kconfig).
list(TRANSFORM desk_sources PREPEND "../" OUTPUT_VARIABLE desk_sources_here)
get_target_property(desk_links xiaotai_desk INTERFACE_LINK_LIBRARIES)
xiaotai_host_test(desk_live_business_small_book SOURCES ${live_business_sources} ${desk_sources_here}
    LINK ${desk_links} xiaotai_hal INCLUDE ../include ../src)
target_compile_definitions(desk_live_business_small_book PRIVATE CONFIG_XIAOTAI_DESK_CONTACTS_MAX=16)

foreach(target desk_live_business desk_live_business_small_book)
    if(TEST ${target})
        target_link_options(${target} PRIVATE ${live_business_wraps})
        set_tests_properties(${target} PROPERTIES TIMEOUT 30)
    endif()
endforeach()

# Replay the opt-in local session paths in separate processes. Their test
# clocks and owners must not be linked into the default desk application.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    function(desk_local_case name)
        xiaotai_host_test(desk_local_${name} SOURCES ${ARGN}
            INCLUDE_ONLY xiaotai_desk
            INCLUDE ../src ../companion ../../identity/include ../../identity/src
                    ../../cloud/include ../../room/include
            LINK xiaotai_port m)
        target_compile_definitions(desk_local_${name} PRIVATE XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
    endfunction()
    # Link both local switches together without changing the default desk target.
    xiaotai_host_require(xiaotai_identity)
    add_library(desk_local_session STATIC ${desk_sources_here}
        "${XIAOTAI_ROOT}/tests/host/terminal/local_media_fixture.c"
        "${XIAOTAI_ROOT}/net/api/src/cloud_recognition.c"
        "${XIAOTAI_ROOT}/net/api/src/recognition_json.c"
        ../../ai_chat/src/ai_wire.c ../../identity/src/live_choices.c
        ../src/live_session_inputs.c ../src/live_session_watch.c ../src/live_session_observe.c
        ../src/live_session_local.c ../src/live_session_sound.c ../companion/sound_results.c
        ../companion/sound_worker.c ../companion/vision_alarm.c ../companion/vision_rules.c
        ../companion/scene_evidence.c)
    target_include_directories(desk_local_session PUBLIC ../include ../src ../companion
        ../../identity/include ../../identity/src ../../cloud/include ../../ai_chat/src ../../room/include)
    target_compile_definitions(desk_local_session PUBLIC XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
    target_compile_definitions(desk_local_session PRIVATE XIAOTAI_CLOUD_RECOGNITION=1)
    target_compile_options(desk_local_session PRIVATE -ffunction-sections -fdata-sections)
    target_link_libraries(desk_local_session PUBLIC ${desk_links} xiaotai_hal xiaotai_identity m)
    xiaotai_host_test(desk_local_ai_send
        SOURCES local_ai_reply_test.c LINK desk_local_session)
    xiaotai_host_test(desk_local_ai_stack STACK
        SOURCES local_ai_reply_test.c LINK desk_local_session)
    target_compile_definitions(desk_local_ai_stack PRIVATE MEASURE_AI_REPLY=1)
    xiaotai_host_test(desk_local_profile
        SOURCES ../src/live_session_profile_test.c LINK desk_local_session)
    xiaotai_host_test(desk_local_ringing
        SOURCES "${XIAOTAI_ROOT}/tests/host/terminal/ringing_test.c" LINK desk_local_session)
    foreach(target desk_local_profile desk_local_ringing)
        target_link_options(${target} PRIVATE LINKER:--gc-sections
            LINKER:--wrap=xiaotai_run LINKER:--wrap=live_ota_held_locked)
    endforeach()
    target_link_options(desk_local_ringing PRIVATE LINKER:--wrap=xiaotai_timer_start
        LINKER:--wrap=xiaotai_timer_cancel LINKER:--wrap=xiaotai_lease_request
        LINKER:--wrap=live_sess_add_call_notice LINKER:--wrap=live_sess_start_call_notices)

    desk_local_case(inputs ../src/live_session_inputs_test.c ../src/live_session_inputs.c)
    desk_local_case(handoff ../src/live_session_watch_test.c ../src/live_session_watch.c)
    desk_local_case(observe ../src/live_session_observe_test.c ../src/live_session_observe.c
        ../companion/scene_evidence.c ../companion/vision_rules.c ../companion/vision_alarm.c)
    target_compile_definitions(desk_local_observe PRIVATE XT_WAKE_MODEL=1)
    desk_local_case(sound ../src/live_session_sound_test.c ../src/live_session_sound.c
        ../companion/sound_results.c ../companion/sound_worker.c)
    foreach(target desk_local_handoff desk_local_observe desk_local_sound)
        target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_time_us)
    endforeach()
    target_link_options(desk_local_sound PRIVATE LINKER:--wrap=xiaotai_task_exit)
    desk_local_case(evidence ../companion/scene_evidence_test.c ../companion/scene_evidence.c
        ../companion/vision_rules.c ../companion/vision_alarm.c)
    desk_local_case(results ../companion/sound_results_test.c ../companion/sound_results.c)
    target_compile_options(desk_local_results PRIVATE -ffunction-sections)
    target_link_options(desk_local_results PRIVATE LINKER:--gc-sections)
endif()
