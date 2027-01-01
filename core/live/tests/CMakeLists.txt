# SPDX-License-Identifier: MIT
add_library(live_start_fixture STATIC live_start_fixture.c)
target_include_directories(live_start_fixture PUBLIC . PRIVATE ../src)
target_link_libraries(live_start_fixture PUBLIC xiaotai_desk)

xiaotai_host_test(live_ap_guide SOURCES ap_guide_test.c INCLUDE ../src LINK xiaotai_desk xiaotai_hal)
if(TEST live_ap_guide)
    add_test(NAME live_ap_guide_reset_race COMMAND live_ap_guide race)
    add_test(NAME live_ap_guide_reset_busy COMMAND live_ap_guide busy)
    add_test(NAME live_ap_guide_reset_race_busy COMMAND live_ap_guide race_busy)
    set_tests_properties(live_ap_guide_reset_race live_ap_guide_reset_busy live_ap_guide_reset_race_busy
        PROPERTIES LABELS live TIMEOUT 8)
    set_tests_properties(live_ap_guide PROPERTIES LABELS live TIMEOUT 15)
endif()

xiaotai_host_test(live_ai_start_error SOURCES ai_start_error_test.c
    INCLUDE ../src LINK xiaotai_desk xiaotai_hal TIMEOUT 30)
if(TEST live_ai_start_error)
    target_link_options(live_ai_start_error PRIVATE LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_lease_request
        LINKER:--wrap=xiaotai_mutex_lock LINKER:--wrap=xiaotai_cloud_ai_read)
    set_tests_properties(live_ai_start_error PROPERTIES LABELS live)
endif()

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
    target_link_options(desk_ota_maintenance PRIVATE LINKER:--wrap=xiaotai_restart_request
        LINKER:--wrap=xiaotai_delay_ms LINKER:--wrap=xiaotai_task_wait_notify LINKER:--wrap=xiaotai_signal_init)
endif()

set(live_business_sources live_business_test.c view_devices.c ../../media/tests/camera_fixture.c)
set(live_business_wraps LINKER:--wrap=xiaotai_signal_init LINKER:--wrap=xiaotai_board_selected LINKER:--wrap=xiaotai_lease_request LINKER:--wrap=xiaotai_lease_confirm_return LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_task_create LINKER:--wrap=xiaotai_mem_has_external)
# Exercise the real peer matcher and production invitation adapter alongside the fake media bridge.
list(APPEND live_business_wraps LINKER:--wrap=live_sess_revoke_owner
    LINKER:--wrap=xiaotai_cloud_service_rtc_hold_audio LINKER:--wrap=xiaotai_cloud_service_rtc_resume_audio
    LINKER:--wrap=xiaotai_cloud_service_reject_invitation
    LINKER:--wrap=cloud_rtc_live_is_owner_thread LINKER:--wrap=cloud_rtc_live_is_connected
    LINKER:--wrap=cloud_rtc_live_is_stopping LINKER:--wrap=cloud_rtc_live_set_notify LINKER:--wrap=cloud_rtc_live_bind)
xiaotai_host_test(desk_live_business SOURCES ${live_business_sources} LINK xiaotai_desk xiaotai_hal INCLUDE ../src)
if(TEST desk_live_business)
    add_test(NAME live_binding_countdown COMMAND desk_live_business v3_contract)
    set_tests_properties(live_binding_countdown PROPERTIES LABELS live TIMEOUT 30)
    add_test(NAME live_ai_audio_dial COMMAND desk_live_business ai_audio_dial)
    add_test(NAME live_local_guide COMMAND desk_live_business local_guide)
    add_test(NAME live_guide_revoke COMMAND desk_live_business guide_revoke)
    add_test(NAME live_guide_reconfigure COMMAND desk_live_business guide_reconfigure)
    add_test(NAME live_guide_factory COMMAND desk_live_business guide_factory)
    set_tests_properties(live_local_guide live_guide_revoke live_guide_reconfigure live_guide_factory
        PROPERTIES LABELS live TIMEOUT 30)
    add_test(NAME live_ai_audio_queue COMMAND desk_live_business ai_audio_queue)
    set_tests_properties(live_ai_audio_dial live_ai_audio_queue PROPERTIES LABELS live TIMEOUT 30)
    add_test(NAME desk_live_remote_unbind COMMAND desk_live_business remote_unbind)
    set_tests_properties(desk_live_remote_unbind PROPERTIES LABELS live TIMEOUT 30)
    foreach(peer device wechat)
        add_test(NAME desk_live_unbind_${peer} COMMAND desk_live_business unbind_${peer})
        set_tests_properties(desk_live_unbind_${peer} PROPERTIES LABELS live TIMEOUT 30)
    endforeach()
    foreach(scenario call_rollback call_disconnect call_dial_end call_answer_end call_reset_end call_delivery
                     ring_link call_reconnect_reject call_reconnect_talk call_reconnect_rtc
                     call_reconnect_dial call_reconnect_retry call_reconnect_rebind call_reconnect_device
                     call_reset_timeout)
        add_test(NAME desk_live_business_${scenario} COMMAND desk_live_business ${scenario})
        set_tests_properties(desk_live_business_${scenario} PROPERTIES LABELS live TIMEOUT 10)
    endforeach()
    add_test(NAME desk_live_business_call_http COMMAND desk_live_business call_http)
    set_tests_properties(desk_live_business_call_http PROPERTIES LABELS live TIMEOUT 30)
    add_test(NAME desk_live_business_busy COMMAND desk_live_business busy)
    set_tests_properties(desk_live_business_busy PROPERTIES LABELS live TIMEOUT 30)
    add_test(NAME live_drain_handover COMMAND desk_live_business drain_handover)
    set_tests_properties(live_drain_handover PROPERTIES LABELS live TIMEOUT 30)

    # Recompile the signal gate without video, reusing the desk and its owner-thread doubles.
    add_executable(live_audio_only_signals ${live_business_sources} ../src/call_signal.c)
    target_compile_options(live_audio_only_signals PRIVATE -UNDEBUG)
    target_compile_definitions(live_audio_only_signals PRIVATE XIAOTAI_FEATURE_VIDEO_CALL=0)
    target_include_directories(live_audio_only_signals PRIVATE ../src)
    target_link_libraries(live_audio_only_signals PRIVATE xiaotai_desk xiaotai_hal)
    target_link_options(live_audio_only_signals PRIVATE ${live_business_wraps})
    add_test(NAME live_audio_only_signals COMMAND live_audio_only_signals video_during_ring)
    set_tests_properties(live_audio_only_signals PROPERTIES LABELS live TIMEOUT 30)
endif()

# Compile with the same include order as a generated policy build.
if(XIAOTAI_HOST_SANITIZE)
    get_target_property(policy_links xiaotai_desk INTERFACE_LINK_LIBRARIES)
    add_library(policy_desk STATIC ${desk_sources})
    target_compile_options(policy_desk PRIVATE ${XIAOTAI_HOST_COMPILE_OPTIONS})
    target_include_directories(policy_desk PUBLIC policy ../../desk/include ../include)
    target_compile_definitions(policy_desk PUBLIC TEST_PRODUCT_POLICY=1 PRIVATE XIAOTAI_DESK_OTA=1)
    if(NOT DEFINED XIAOTAI_FEATURE_REMOTE_CONTROL)
        target_compile_definitions(policy_desk PUBLIC XIAOTAI_FEATURE_REMOTE_CONTROL=1)
    endif()
    target_link_libraries(policy_desk PUBLIC ${policy_links})
    xiaotai_host_test(live_policy_calls SOURCES ${live_business_sources}
        INCLUDE ../src LINK policy_desk xiaotai_hal TIMEOUT 40)
    target_link_options(live_policy_calls PRIVATE ${live_business_wraps}
        LINKER:--wrap=live_watch_passive_mask_owner LINKER:--wrap=xiaotai_time_us)
    add_test(NAME live_policy_ai_ring COMMAND live_policy_calls ai_ring)
    set_tests_properties(live_policy_ai_ring PROPERTIES LABELS live TIMEOUT 30)
    add_test(NAME live_policy_standby_ai COMMAND live_policy_calls standby_ai)
    add_test(NAME live_policy_standby_room COMMAND live_policy_calls standby_room)
    add_test(NAME live_policy_standby_manual COMMAND live_policy_calls standby_manual)
    add_test(NAME live_policy_standby_auto COMMAND live_policy_calls standby_auto)
    add_test(NAME live_policy_standby_dial COMMAND live_policy_calls standby_dial)
    add_test(NAME live_policy_standby_observe COMMAND live_policy_calls standby_observe)
    add_test(NAME live_policy_view_priority COMMAND live_policy_calls view_priority)
    set_tests_properties(live_policy_standby_ai live_policy_standby_room live_policy_standby_manual
        live_policy_standby_auto live_policy_standby_dial live_policy_standby_observe live_policy_view_priority
        PROPERTIES LABELS live TIMEOUT 30)
    add_test(NAME live_policy_voice COMMAND live_policy_calls policy_voice)
    add_test(NAME live_policy_room COMMAND live_policy_calls policy_room)
    add_test(NAME live_policy_standby COMMAND live_policy_calls standby)
    add_test(NAME live_policy_resume_abort COMMAND live_policy_calls resume_abort)
    set_tests_properties(live_policy_standby live_policy_resume_abort live_policy_room live_policy_voice PROPERTIES LABELS live TIMEOUT 30)
    xiaotai_host_test(live_policy_ota SOURCES live_ota_actions_test.c
        INCLUDE ../src LINK policy_desk xiaotai_hal TIMEOUT 30)
    add_test(NAME live_policy_ota_standby COMMAND live_policy_ota standby)
    add_test(NAME live_policy_ota_stop COMMAND live_policy_ota stop)
    set_tests_properties(live_policy_ota_standby live_policy_ota_stop PROPERTIES LABELS live TIMEOUT 20)
    target_link_options(live_policy_ota PRIVATE "$<TARGET_PROPERTY:desk_ota_actions,LINK_OPTIONS>"
        LINKER:--wrap=live_watch_passive_mask_owner)
endif()

# The contacts capacity case on the business built as for a board without
# external RAM (core/desk/Kconfig).
get_target_property(desk_links xiaotai_desk INTERFACE_LINK_LIBRARIES)
xiaotai_host_test(desk_live_business_small_book SOURCES ${live_business_sources} ${desk_sources}
    LINK ${desk_links} xiaotai_hal INCLUDE ../../desk/include ../src)
target_compile_definitions(desk_live_business_small_book PRIVATE CONFIG_XIAOTAI_DESK_CONTACTS_MAX=16)

foreach(target desk_live_business desk_live_business_small_book)
    if(TEST ${target})
        target_link_options(${target} PRIVATE ${live_business_wraps})
        set_tests_properties(${target} PROPERTIES TIMEOUT 30)
    endif()
endforeach()

xiaotai_host_test(desk_local_sound SOURCES live_session_sound_test.c ../src/live_session_sound.c
    ../../desk/companion/sound_results.c ../../desk/companion/sound_worker.c
    INCLUDE_ONLY xiaotai_desk INCLUDE ../src ../../desk/companion ../../identity/include
    ../../identity/src ../../cloud/include ../../room/include LINK xiaotai_port m TIMEOUT 20)
target_compile_definitions(desk_local_sound PRIVATE XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1
    SOUND_TEST_WRAP_WAITS=1)
target_link_options(desk_local_sound PRIVATE LINKER:--wrap=xiaotai_time_us LINKER:--wrap=xiaotai_task_exit
    LINKER:--wrap=xiaotai_delay_ms LINKER:--wrap=xiaotai_signal_take)

foreach(target desk_local_observe desk_local_observe_audio)
    xiaotai_host_test(${target} SOURCES live_session_observe_test.c ../src/live_session_observe.c
        ../../desk/companion/scene_evidence.c ../../desk/companion/vision_rules.c ../../desk/companion/vision_alarm.c
        INCLUDE_ONLY xiaotai_desk INCLUDE ../src ../../desk/companion ../../identity/include
        ../../identity/src ../../cloud/include ../../room/include LINK xiaotai_port m)
    target_compile_definitions(${target} PRIVATE XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1 XT_WAKE_MODEL=1)
    target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_time_us)
endforeach()
target_compile_definitions(desk_local_observe_audio PRIVATE XIAOTAI_FEATURE_WECHAT=1 XIAOTAI_FEATURE_VIDEO_CALL=0)

# Replay the opt-in local session paths in separate processes. Their test
# clocks and owners must not be linked into the default desk application.
if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE) AND NOT CMAKE_CROSSCOMPILING)
    function(desk_local_case name)
        xiaotai_host_test(desk_local_${name} SOURCES ${ARGN}
            INCLUDE_ONLY xiaotai_desk
            INCLUDE ../src ../../desk/companion ../../identity/include ../../identity/src
                    ../../cloud/include ../../room/include
            LINK xiaotai_port m)
        target_compile_definitions(desk_local_${name} PRIVATE XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
    endfunction()
    # Link both local switches together without changing the default desk target.
    xiaotai_host_require(xiaotai_identity)
    add_library(desk_local_session STATIC ${desk_sources}
        "${XIAOTAI_ROOT}/tests/host/terminal/local_media_fixture.c"
        "${XIAOTAI_ROOT}/net/api/src/cloud_recognition.c"
        "${XIAOTAI_ROOT}/net/api/src/recognition_json.c"
        ../../identity/src/live_choices.c
        ${xiaotai_live_local_sources} ../../desk/companion/sound_results.c
        ../../desk/companion/sound_worker.c ../../desk/companion/vision_alarm.c ../../desk/companion/vision_rules.c
        ../../desk/companion/scene_evidence.c)
    target_include_directories(desk_local_session PUBLIC ../../desk/include ../src ../../desk/companion
        ../../identity/include ../../identity/src ../../cloud/include ../../room/include)
    target_compile_definitions(desk_local_session PUBLIC XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
    target_compile_definitions(desk_local_session PRIVATE XIAOTAI_CLOUD_RECOGNITION=1)
    target_compile_options(desk_local_session PRIVATE -ffunction-sections -fdata-sections)
    target_link_libraries(desk_local_session PUBLIC ${desk_links} xiaotai_hal xiaotai_identity m)
    # Keep the pre-media abort guard even when pipeline.c supplies the real API.
    target_link_options(desk_local_session INTERFACE LINKER:--wrap=xiaotai_media_set_inputs)
    # Select the test policy for invitation admission and the answer-time recheck.
    xiaotai_host_test(desk_local_ringing
        SOURCES "${XIAOTAI_ROOT}/tests/host/terminal/ringing_test.c" ../src/call_signal.c ../src/call_ring.c
        INCLUDE policy LINK desk_local_session)
    target_compile_definitions(desk_local_ringing PRIVATE TEST_PRODUCT_POLICY=1)
    target_link_options(desk_local_ringing PRIVATE LINKER:--gc-sections
        LINKER:--wrap=xiaotai_run LINKER:--wrap=live_ota_held_locked
        LINKER:--wrap=xiaotai_timer_start LINKER:--wrap=xiaotai_timer_cancel LINKER:--wrap=xiaotai_lease_request
        LINKER:--wrap=live_sess_add_call_notice LINKER:--wrap=live_sess_start_call_notices)
    if(TEST desk_local_ringing)
        add_test(NAME desk_local_ringing_reject COMMAND desk_local_ringing reject)
        add_test(NAME desk_local_ringing_audio COMMAND desk_local_ringing fallback_audio)
        set_tests_properties(desk_local_ringing_reject desk_local_ringing_audio PROPERTIES LABELS live TIMEOUT 30)
    endif()
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(desk_local_opening SOURCES live_opening_test.c LINK desk_local_session)
    target_link_options(desk_local_opening PRIVATE LINKER:--wrap=xiaotai_time_us LINKER:--wrap=xiaotai_run
        LINKER:--wrap=xiaotai_timer_start LINKER:--wrap=xiaotai_timer_cancel
        LINKER:--wrap=live_sess_enqueue_ai_io)
    xiaotai_host_test(desk_local_ai_send
        SOURCES local_ai_reply_test.c LINK desk_local_session)
    xiaotai_host_test(desk_local_ai_stack STACK
        SOURCES local_ai_reply_test.c LINK desk_local_session)
    target_compile_definitions(desk_local_ai_stack PRIVATE MEASURE_AI_REPLY=1)
    xiaotai_host_test(desk_local_profile
        SOURCES live_session_profile_test.c LINK desk_local_session)
    target_link_options(desk_local_profile PRIVATE LINKER:--gc-sections
        LINKER:--wrap=xiaotai_run LINKER:--wrap=live_ota_held_locked)
    target_link_options(desk_local_profile PRIVATE LINKER:--wrap=xiaotai_framework_active
        LINKER:--wrap=live_observation_reset_owner LINKER:--wrap=sound_worker_shutdown)

    desk_local_case(inputs live_session_inputs_test.c ../src/live_session_inputs.c)
    desk_local_case(handoff live_session_watch_test.c ../src/live_session_watch.c ../src/call_ring.c)
    target_compile_definitions(desk_local_handoff PRIVATE TEST_CALL_RING=1)
    target_compile_options(desk_local_handoff PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(desk_local_handoff PRIVATE LINKER:--gc-sections)
    target_link_options(desk_local_handoff PRIVATE LINKER:--wrap=xiaotai_time_us)
    desk_local_case(evidence ../../desk/companion/scene_evidence_test.c ../../desk/companion/scene_evidence.c
        ../../desk/companion/vision_rules.c ../../desk/companion/vision_alarm.c)
    desk_local_case(results ../../desk/companion/sound_results_test.c ../../desk/companion/sound_results.c)
    target_compile_options(desk_local_results PRIVATE -ffunction-sections)
    target_link_options(desk_local_results PRIVATE LINKER:--gc-sections)
endif()

xiaotai_host_test(live_call_sm SOURCES call_sm_test.c
    INCLUDE ../src INCLUDE_ONLY xiaotai_framework xiaotai_port)
xiaotai_host_test(live_session_call SOURCES call_confirmation_test.c
    INCLUDE ../src LINK xiaotai_desk xiaotai_hal TIMEOUT 15)
target_link_options(live_session_call PRIVATE LINKER:--wrap=live_sess_enqueue_ai_io
    LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_timer_start)
xiaotai_host_test(live_room_sm SOURCES room_sm_test.c
    INCLUDE ../src INCLUDE_ONLY xiaotai_framework xiaotai_port)

xiaotai_host_test(desk_domain_sm SOURCES domain_sm_test.c INCLUDE ../src)

# Compare independent translation units with the provider switches paired.
xiaotai_host_test(live_state_layout SOURCES live_state_layout_test.c live_state_layout_local.c
    INCLUDE ../src INCLUDE_ONLY xiaotai_desk)
set_source_files_properties(live_state_layout_test.c PROPERTIES
    COMPILE_DEFINITIONS "XIAOTAI_LIVE_LOCAL_UI=0;XIAOTAI_LIVE_PACKET_AUDIO=0")
set_source_files_properties(live_state_layout_local.c PROPERTIES
    COMPILE_DEFINITIONS "XIAOTAI_LIVE_LOCAL_UI=1;XIAOTAI_LIVE_PACKET_AUDIO=1")

xiaotai_host_test(live_headless_profile SOURCES live_headless_profile_test.c LINK xiaotai_desk xiaotai_hal)

# Check the existing prefix with and without the optional station members.
if(XIAOTAI_HOST_SANITIZE)
    configure_file(guide_prompt_contract_test.c guide_prompt_contract_test.cpp COPYONLY)
    foreach(suffix "" "_local")
        set(prefix live_guide_contract${suffix})
        xiaotai_host_test(live_guide_contract${suffix}_c11 SOURCES guide_prompt_contract_test.c INCLUDE_ONLY xiaotai_desk xiaotai_hal)
        set_target_properties(${prefix}_c11 PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS OFF)
        foreach(std 17 20)
            xiaotai_host_test(live_guide_contract${suffix}_cpp${std} SOURCES "${CMAKE_CURRENT_BINARY_DIR}/guide_prompt_contract_test.cpp"
                              INCLUDE_ONLY xiaotai_desk xiaotai_hal)
            set_target_properties(${prefix}_cpp${std} PROPERTIES CXX_STANDARD ${std} CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS OFF)
        endforeach()
        set_property(TARGET ${prefix}_c11 ${prefix}_cpp17 ${prefix}_cpp20 APPEND PROPERTY COMPILE_OPTIONS
                     -Wall -Wextra -Werror -pedantic-errors)
    endforeach()
    set_property(TARGET live_guide_contract_local_c11 live_guide_contract_local_cpp17 live_guide_contract_local_cpp20
                 APPEND PROPERTY COMPILE_DEFINITIONS XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
endif()

# Compile the actual providers and state machines together for each product.
foreach(bits default 111111 001000 111100 100010 010000 000100 000001 000000)
    set(target core_live_features_${bits})
    xiaotai_host_test(${target} SOURCES feature_pruning_test.c ${xiaotai_live_sources}
        ../../call/src/call.c ../../ai_chat/src/ai_chat.c ../../intercom/src/intercom.c
        ../../call/src/cloud_link.c ../../call/src/cloud_sim.c
        INCLUDE ../src ../include ../../desk/include ../../call/include ../../ai_chat/include ../../intercom/include
        LINK xiaotai_framework xiaotai_api xiaotai_media xiaotai_hal)
    set_property(TARGET ${target} PROPERTY C_EXTENSIONS OFF)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(${target} PRIVATE _POSIX_C_SOURCE=200809L) # strnlen
    endif()
    target_compile_definitions(${target} PRIVATE XIAOTAI_CALL_CLOUD_LINK=1)
    if(NOT bits STREQUAL "default")
        set(index 0)
        foreach(feature CALL WECHAT AI_TALK ROOM LIVE_VIEW VIDEO_CALL)
            string(SUBSTRING "${bits}" ${index} 1 value)
            target_compile_definitions(${target} PRIVATE XIAOTAI_FEATURE_${feature}=${value})
            math(EXPR index "${index} + 1")
        endforeach()
    endif()
    target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_task_create
        LINKER:--wrap=xiaotai_timer_start LINKER:--wrap=xiaotai_lease_request)
endforeach()

xiaotai_host_test(desk_audio_control SOURCES audio_control_test.c LINK xiaotai_desk xiaotai_hal)
if(TEST desk_audio_control)
    target_link_options(desk_audio_control PRIVATE LINKER:--wrap=xiaotai_signal_take
        LINKER:--wrap=xiaotai_cloud_service_rtc_hold_audio
        LINKER:--wrap=xiaotai_cloud_service_rtc_resume_audio)
endif()

foreach(view 0 1)
    set(target core_remote_control_view_${view})
    xiaotai_host_test(${target} SOURCES remote_control_test.c ../../call/src/cloud_link.c ${xiaotai_live_sources}
        INCLUDE ../src ../include ../../desk/include ../../call/include ../../ai_chat/include ../../intercom/include
        LINK xiaotai_framework xiaotai_api xiaotai_media xiaotai_hal)
    target_compile_definitions(${target} PRIVATE XIAOTAI_FEATURE_CALL=0 XIAOTAI_FEATURE_WECHAT=0
        XIAOTAI_FEATURE_AI_TALK=0 XIAOTAI_FEATURE_ROOM=0 XIAOTAI_FEATURE_VIDEO_CALL=0
        XIAOTAI_FEATURE_LIVE_VIEW=${view} XIAOTAI_FEATURE_REMOTE_CONTROL=1)
    target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_lease_request)
endforeach()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(live_device_wake SOURCES device_wake_test.c ../src/live_session_observe.c ../src/live_session_wake.c
        INCLUDE ../src INCLUDE_ONLY xiaotai_desk xiaotai_media xiaotai_api xiaotai_framework xiaotai_port)
    target_compile_definitions(live_device_wake PRIVATE XT_LIVE_WAKE=1)
    target_compile_options(live_device_wake PRIVATE -DNDEBUG -ffunction-sections)
    target_link_options(live_device_wake PRIVATE LINKER:--gc-sections)

    xiaotai_host_test(live_device_reset SOURCES device_reset_test.c ${xiaotai_live_sources}
        ../src/live_session_watch.c ../src/live_session_observe.c ../src/live_session_wake.c
        INCLUDE ../src LINK xiaotai_desk xiaotai_hal TIMEOUT 10)
    target_compile_definitions(live_device_reset PRIVATE XT_LIVE_WAKE=1)
    target_compile_options(live_device_reset PRIVATE -DNDEBUG)
    foreach(symbol xiaotai_timer_start xiaotai_timer_cancel xiaotai_run xiaotai_media_prepare
            xiaotai_media_enable_local xiaotai_media_start xiaotai_media_get_local_status xiaotai_media_stop)
        target_link_options(live_device_reset PRIVATE LINKER:--wrap=${symbol})
    endforeach()
    foreach(case revoke timer race owner busy)
        add_test(NAME live_device_reset_${case} COMMAND live_device_reset ${case})
        set_tests_properties(live_device_reset_${case} PROPERTIES LABELS live TIMEOUT 10)
    endforeach()
endif()
