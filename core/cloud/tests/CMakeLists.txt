# SPDX-License-Identifier: MIT
xiaotai_live_entry_headers()
# Only the startup fixture needs the composition root's options and provider stubs.
set_property(SOURCE live_start_test.c APPEND PROPERTY INCLUDE_DIRECTORIES
    "${live_root}/assembly" "${live_root}/net/include"
    "${live_root}/app/status_panel/include" "${live_root}/app/desk_console/include")
xiaotai_host_test(cloud SOURCES cloud_test.c LINK xiaotai_cloud)
target_link_options(cloud PRIVATE LINKER:--wrap=xiaotai_cloud_service_selftest)
xiaotai_host_test(cloud_desk_ui SOURCES desk_ui_selftest_test.c LINK xiaotai_cloud TIMEOUT 30)
# A blank board's binding end to end: code, grant, the identity stored and
# loaded again after a restart, the signed login.
xiaotai_host_require(xiaotai_identity xiaotai_framework)
xiaotai_host_test(cloud_onboard SOURCES onboard_chain_test.c LINK xiaotai_cloud identity_binding_fixture xiaotai_framework)

target_link_options(cloud_onboard PRIVATE LINKER:--wrap=xiaotai_clock_synced
    LINKER:--wrap=xiaotai_mqtt_create_with_options LINKER:--wrap=xiaotai_mqtt_subscribe)

# Exercise the real cloud service, replacing only the host's external peers.
xiaotai_host_test(cloud_first_bind SOURCES first_bind_test.c LINK xiaotai_cloud identity_binding_fixture)
target_link_options(cloud_first_bind PRIVATE
    LINKER:--wrap=xiaotai_kv_backend_commit LINKER:--wrap=xiaotai_kv_get_str
    LINKER:--wrap=xiaotai_kv_get_blob_strict
    LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_mqtt_create_with_options
    LINKER:--wrap=xiaotai_mqtt_wait_stopped LINKER:--wrap=xiaotai_mqtt_subscribe LINKER:--wrap=xiaotai_mqtt_publish)

target_include_directories(cloud_first_bind PRIVATE ../src)

foreach(case cache empty expired changed reentry unready zero malformed rejected pending_conflict
             lost candidate busy async dirty erase silent record rollback tails closed confirm_fault reload
             erased_confirm erased_retry erasing erase_failed check_io committed committed_record
             late_conflict late_malformed pending_rejected saved_malformed reload_io partial_erase_reload)
    add_test(NAME cloud_bind_${case} COMMAND cloud_first_bind ${case})
    set_tests_properties(cloud_bind_${case} PROPERTIES LABELS cloud TIMEOUT 10)
endforeach()

xiaotai_host_test(cloud_live_binding SOURCES live_binding_test.c LINK xiaotai_cloud xiaotai_desk identity_binding_fixture xiaotai_framework)
target_link_options(cloud_live_binding PRIVATE
    LINKER:--wrap=xiaotai_delay_ms LINKER:--wrap=xiaotai_signal_take
    LINKER:--wrap=xiaotai_kv_backend_commit LINKER:--wrap=xiaotai_kv_get_str
    LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_mqtt_create_with_options
    LINKER:--wrap=xiaotai_mqtt_subscribe LINKER:--wrap=xiaotai_mqtt_publish
    LINKER:--wrap=xiaotai_cloud_service_bind_close LINKER:--wrap=xiaotai_task_create
    LINKER:--wrap=xiaotai_mem_calloc LINKER:--wrap=xiaotai_mem_has_external LINKER:--wrap=xiaotai_signal_init
    LINKER:--wrap=xiaotai_signal_deinit LINKER:--wrap=xiaotai_mutex_init LINKER:--wrap=xiaotai_mutex_deinit
    LINKER:--wrap=xiaotai_mem_free)
target_include_directories(cloud_live_binding PRIVATE ../src)
if(TEST cloud_live_binding)
    set_tests_properties(cloud_live_binding PROPERTIES LABELS cloud TIMEOUT 30)
endif()

xiaotai_host_test(cloud_live_start SOURCES live_start_test.c LINK xiaotai_live_start live_start_fixture INCLUDE_ONLY xiaotai_hal)
target_include_directories(cloud_live_start PRIVATE ../src)
# Profiles come from the configured API library, even when the test builds
# an independent all-off assembly against it.
string(REPLACE "XIAOTAI_FEATURE_" "TEST_PROFILE_" profile_features "${core_feature_definitions}")
set_property(SOURCE live_start_test.c APPEND PROPERTY COMPILE_DEFINITIONS ${profile_features})
target_compile_definitions(cloud_live_start PRIVATE LIVE_CONTACT_TEST=1 LIVE_BIND_VOICE_TEST=1 ${core_feature_definitions})
target_link_options(cloud_live_start PRIVATE
    LINKER:--wrap=xiaotai_live_set_cloud LINKER:--wrap=xiaotai_live_wait_workers_idle
    LINKER:--wrap=xiaotai_cloud_service_connection_snapshot LINKER:--wrap=xiaotai_cloud_service_reject_invitation
    LINKER:--wrap=xiaotai_cloud_service_bind_fetch_tts LINKER:--wrap=xiaotai_media_load_prompt
    LINKER:--wrap=xiaotai_live_set_media
    LINKER:--wrap=xiaotai_media_prompt_start LINKER:--wrap=xiaotai_media_prompt_cancel
    LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_cloud_ai_tool_reply
    LINKER:--wrap=live_contacts_commit LINKER:--wrap=xiaotai_live_set_resident
    LINKER:--wrap=xiaotai_cloud_service_contacts LINKER:--wrap=xiaotai_cloud_service_wechat_contact_get
    LINKER:--wrap=xiaotai_hal_live_prepare LINKER:--wrap=xiaotai_net_live_pump_get
    LINKER:--wrap=xiaotai_live_business_install LINKER:--wrap=xiaotai_framework_start
    LINKER:--wrap=xiaotai_mqtt_create LINKER:--wrap=xiaotai_mqtt_create_with_options LINKER:--wrap=xiaotai_mqtt_subscribe
    LINKER:--wrap=xiaotai_mqtt_publish LINKER:--wrap=xiaotai_presence_publish
    LINKER:--wrap=xiaotai_cloud_service_online_start LINKER:--wrap=xiaotai_cloud_service_online_stop
    LINKER:--wrap=xiaotai_clock_sync
    LINKER:--wrap=xiaotai_cloud_service_online_generation LINKER:--wrap=xiaotai_cloud_service_online_snapshot
    LINKER:--wrap=xiaotai_cloud_service_session_login_with_client_id LINKER:--wrap=cloud_login_step LINKER:--wrap=xiaotai_cloud_service_bind_receive
    LINKER:--wrap=xiaotai_cloud_service_session_destroy LINKER:--wrap=first_identity_install
    LINKER:--wrap=xiaotai_live_set_binding
    LINKER:--wrap=xiaotai_mem_free LINKER:--wrap=xiaotai_live_wipe LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_restart
    LINKER:--wrap=xiaotai_intent_post LINKER:--wrap=xiaotai_task_exit
    LINKER:--wrap=xiaotai_task_create LINKER:--wrap=xiaotai_mem_has_external
    LINKER:--wrap=xiaotai_kv_backend_commit LINKER:--wrap=xiaotai_media_request_key
    LINKER:--wrap=xiaotai_cloud_service_session_create)
# Use the generated policy and the same entry and cloud assembly as normal startup.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(guide_dir "${CMAKE_CURRENT_BINARY_DIR}/guide_policy")
set(key_app "${live_root}/app/headless_key")
set(guide_product "${live_root}/products/voice-companion/product.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${guide_product}"
    "${key_app}/tests/input.json" "${live_root}/tools/generate_3_0_config.py"
    "${live_root}/tools/firmware/product_policy_codegen.py")
execute_process(COMMAND "${Python3_EXECUTABLE}" -B tools/generate_3_0_config.py
    --board "${key_app}/tests/input.json" --product "${guide_product}" --out "${guide_dir}"
    WORKING_DIRECTORY "${live_root}" RESULT_VARIABLE guide_status)
if(NOT guide_status EQUAL 0)
    message(FATAL_ERROR "Cannot generate the local guide host policy")
endif()
configure_file("${guide_dir}/xiaotai_product_policy_gen.h" "${guide_dir}/xiaotai_selected_policy.h" COPYONLY)
xiaotai_host_test(cloud_local_guide SOURCES live_start_test.c ${live_sources}
    "${key_app}/headless_key.c" "${key_app}/tests/guide_input.c" "${live_root}/app/ui_core/src/key_gesture.c"
    INCLUDE "${guide_dir}" "${key_app}" "${live_root}/app/ui_core/include" ../assembly ../src
    LINK live_start_fixture xiaotai_cloud xiaotai_desk xiaotai_identity xiaotai_media
         xiaotai_framework xiaotai_at INCLUDE_ONLY xiaotai_hal TIMEOUT 30)
target_compile_definitions(cloud_local_guide PRIVATE LIVE_CONTACT_TEST=1 LIVE_BIND_VOICE_TEST=1 LIVE_GUIDE_TEST=1)
target_link_options(cloud_local_guide PRIVATE "$<TARGET_PROPERTY:cloud_live_start,LINK_OPTIONS>"
    LINKER:--wrap=xiaotai_live_set_system_hooks LINKER:--wrap=xiaotai_live_binding_configure
    LINKER:--wrap=xiaotai_ui_snapshot LINKER:--wrap=xiaotai_media_get_output LINKER:--wrap=xiaotai_timer_start)
include(../assembly/local_guide.cmake)
xiaotai_target_local_guide(cloud_local_guide "${guide_dir}")
if(TEST cloud_local_guide)
    foreach(entry IN ITEMS generic idf)
        add_test(NAME cloud_guide_build_${entry} COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/guide_build_test.py" "${entry}" "${CMAKE_COMMAND}" "${CMAKE_GENERATOR}")
        set_tests_properties(cloud_guide_build_${entry} PROPERTIES LABELS cloud TIMEOUT 120)
    endforeach()
    add_test(NAME cloud_local_guide_screen COMMAND cloud_local_guide screen)
    foreach(scenario IN ITEMS busy_start busy_play reset natural)
        add_test(NAME cloud_local_guide_${scenario} COMMAND cloud_local_guide ${scenario})
        set_tests_properties(cloud_local_guide_${scenario} PROPERTIES LABELS cloud TIMEOUT 15)
    endforeach()
    add_test(NAME cloud_local_guide_embed COMMAND "${CMAKE_COMMAND}" "-Dpolicy=${guide_dir}"
        "-Dgenerator=${CMAKE_GENERATOR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/guide_embed_test.cmake")
    set_tests_properties(cloud_local_guide_screen cloud_local_guide_embed PROPERTIES LABELS cloud TIMEOUT 30)
endif()

xiaotai_host_test(cloud_policy SOURCES live_start_test.c ${live_sources}
    INCLUDE policy ../assembly ../src LINK live_start_fixture xiaotai_cloud xiaotai_desk
    xiaotai_identity xiaotai_media xiaotai_framework xiaotai_at INCLUDE_ONLY xiaotai_hal TIMEOUT 40)
target_compile_definitions(cloud_policy PRIVATE TEST_PRODUCT_POLICY=1 TEST_CLOCK_CONFIG=1
    LIVE_CONTACT_TEST=1 LIVE_BIND_VOICE_TEST=1 ${core_feature_definitions})
target_link_options(cloud_policy PRIVATE "$<TARGET_PROPERTY:cloud_live_start,LINK_OPTIONS>"
    LINKER:--wrap=xiaotai_live_binding_configure LINKER:--wrap=xiaotai_live_set_system_hooks
    LINKER:--wrap=xiaotai_clock_init)
if(TEST cloud_policy)
    include("../assembly/local_guide.cmake")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/guide/xiaotai_product_config.h"
        "#define XIAOTAI_AP_GUIDE_PROMPT \"ap_provisioning_guide_8k.wav\"\n")
    xiaotai_target_local_guide(cloud_policy "${CMAKE_CURRENT_BINARY_DIR}/guide")
    add_test(NAME cloud_ap_guide COMMAND cloud_policy ap_guide)
    add_test(NAME cloud_ap_guide_disabled COMMAND cloud_live_start ap_guide)
    set_tests_properties(cloud_ap_guide cloud_ap_guide_disabled PROPERTIES LABELS cloud TIMEOUT 30)
    add_test(NAME cloud_policy_clock COMMAND cloud_policy p0_4)
    add_test(NAME cloud_live_start_bind_clock_fail COMMAND cloud_policy bind_clock_fail)
    set_tests_properties(cloud_live_start_bind_clock_fail PROPERTIES LABELS cloud TIMEOUT 10)
    add_test(NAME cloud_policy_voice COMMAND cloud_policy bind_voice)
    add_test(NAME cloud_policy_confirm COMMAND cloud_policy optin_bind)
    add_test(NAME cloud_policy_priority COMMAND cloud_policy priority)
    set_tests_properties(cloud_policy_priority cloud_policy_confirm cloud_policy_clock cloud_policy_voice PROPERTIES LABELS cloud TIMEOUT 40)
endif()

# Exercise product selection at the composition root without changing the default live entry.
xiaotai_host_test(assembly_companion_lifecycle SOURCES live_start_test.c "${live_entry}"
    LINK xiaotai_live_start live_start_fixture INCLUDE_ONLY xiaotai_hal INCLUDE ../src)
target_compile_definitions(assembly_companion_lifecycle PRIVATE XIAOTAI_LIVE_COMPANION=1
    LIVE_CONTACT_TEST=1 LIVE_BIND_VOICE_TEST=1)
target_link_options(assembly_companion_lifecycle PRIVATE "$<TARGET_PROPERTY:cloud_live_start,LINK_OPTIONS>")

# A product without sessions must still boot, bind and drain. Compile the
# actual assembly here so disabled static adapters are checked under -Werror.
add_executable(cloud_features_off ${live_sources} live_start_test.c feature_subscriptions.c)
target_compile_options(cloud_features_off PRIVATE -UNDEBUG)
target_include_directories(cloud_features_off PRIVATE ../assembly ../src
    $<TARGET_PROPERTY:xiaotai_hal,INTERFACE_INCLUDE_DIRECTORIES>)
target_compile_definitions(cloud_features_off PRIVATE LIVE_CONTACT_TEST=1 LIVE_BIND_VOICE_TEST=1
    XIAOTAI_FEATURE_CALL=0 XIAOTAI_FEATURE_WECHAT=0 XIAOTAI_FEATURE_AI_TALK=0
    XIAOTAI_FEATURE_ROOM=0 XIAOTAI_FEATURE_LIVE_VIEW=0 XIAOTAI_FEATURE_VIDEO_CALL=0)
target_link_libraries(cloud_features_off PRIVATE live_start_fixture xiaotai_cloud xiaotai_desk
    xiaotai_identity xiaotai_media xiaotai_framework xiaotai_at)
target_link_options(cloud_features_off PRIVATE "$<TARGET_PROPERTY:cloud_live_start,LINK_OPTIONS>"
    LINKER:--wrap=xiaotai_event_subscribe)
add_test(NAME cloud_features_off COMMAND cloud_features_off lifecycle)
set_tests_properties(cloud_features_off PROPERTIES LABELS cloud TIMEOUT 30)
add_test(NAME cloud_features_off_bind_voice COMMAND cloud_features_off bind_voice)
set_tests_properties(cloud_features_off_bind_voice PROPERTIES LABELS cloud TIMEOUT 40)

# Same application entry point, with the real cloud receive-pool path enabled.
xiaotai_host_test(cloud_live_start_rx_pool SOURCES live_start_test.c
    LINK xiaotai_live_start live_start_fixture cloud_rx_fixture INCLUDE_ONLY xiaotai_hal)
target_include_directories(cloud_live_start_rx_pool PRIVATE ../src)
target_compile_definitions(cloud_live_start_rx_pool PRIVATE LIVE_RX_POOL_TEST=1 LIVE_CONTACT_TEST=1 LIVE_BIND_VOICE_TEST=1)
target_link_options(cloud_live_start_rx_pool PRIVATE "$<TARGET_PROPERTY:cloud_live_start,LINK_OPTIONS>"
    LINKER:--wrap=xiaotai_mem_alloc LINKER:--wrap=xiaotai_media_get_video_capabilities
    LINKER:--wrap=xiaotai_live_feed_rtc_event)
if(TEST cloud_live_start_rx_pool)
    foreach(mode send receive duplex unavailable)
        add_test(NAME cloud_live_start_rx_pool_${mode} COMMAND cloud_live_start_rx_pool ${mode})
        set_tests_properties(cloud_live_start_rx_pool_${mode} PROPERTIES LABELS cloud TIMEOUT 30)
    endforeach()
endif()

if(TEST cloud_live_start)
    set_tests_properties(cloud_live_start PROPERTIES LABELS cloud TIMEOUT 30)
    add_test(NAME cloud_live_start_bind_voice COMMAND cloud_live_start bind_voice)
    set_tests_properties(cloud_live_start_bind_voice PROPERTIES LABELS cloud TIMEOUT 40)
    add_test(NAME cloud_live_start_ota_health COMMAND cloud_live_start ota_health)
    set_tests_properties(cloud_live_start_ota_health PROPERTIES LABELS cloud TIMEOUT 30)
    add_test(NAME assembly_cloud_lifecycle COMMAND cloud_live_start lifecycle)
    set_tests_properties(assembly_cloud_lifecycle PROPERTIES LABELS cloud TIMEOUT 30)
    foreach(case contacts_before contacts_after contacts_replaced contacts_network contacts_complete
                 contacts_e2e contacts_pending_update contacts_exhaust contacts_reconnect unbind_commit
                 contacts_rearm contacts_first_busy contacts_mid_busy contacts_read_error contacts_empty contacts_full
                 bind_clock bind_clock_timeout bind_clock_stop
                 bind_eof bind_queue bind_queue_cancel bind_queue_bound bind_deadline
                 bind_fetch_retry bind_cancel_now bind_expiry bind_cancel bind_reconnect bind_task_retry
                 unbind_event unbind_room unbind_reject unbind_race unbind_profile unbind_contacts unbind_refresh
                 issue_160_410 issue_420_replace issue_420_delayed_bound issue_420_save_retry)
        add_test(NAME cloud_live_start_${case} COMMAND cloud_live_start ${case})
        set_tests_properties(cloud_live_start_${case} PROPERTIES LABELS cloud TIMEOUT 40)
    endforeach()
endif()

# Issue #160 P1-3: verify compile-time XIAOTAI_BOARD_ID propagates to both AT+VERSION and /profile.
add_executable(cloud_live_start_board_id ${live_sources} live_start_test.c)
target_compile_options(cloud_live_start_board_id PRIVATE -UNDEBUG)
target_compile_definitions(cloud_live_start_board_id PRIVATE XIAOTAI_BOARD_ID="neutral-ref-board")
if(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM)
    target_compile_definitions(cloud_live_start_board_id PRIVATE XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1)
endif()
target_include_directories(cloud_live_start_board_id PRIVATE ../assembly ../src
    $<TARGET_PROPERTY:xiaotai_hal,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(cloud_live_start_board_id PRIVATE live_start_fixture xiaotai_cloud xiaotai_desk xiaotai_identity xiaotai_media
    xiaotai_framework xiaotai_at)
target_link_options(cloud_live_start_board_id PRIVATE
    LINKER:--wrap=xiaotai_live_set_binding
    LINKER:--wrap=xiaotai_hal_live_prepare LINKER:--wrap=xiaotai_net_live_pump_get
    LINKER:--wrap=xiaotai_live_business_install LINKER:--wrap=xiaotai_framework_start
    LINKER:--wrap=xiaotai_mqtt_create LINKER:--wrap=xiaotai_mqtt_create_with_options LINKER:--wrap=xiaotai_mqtt_subscribe
    LINKER:--wrap=xiaotai_mqtt_publish LINKER:--wrap=xiaotai_presence_publish
    LINKER:--wrap=xiaotai_cloud_service_online_start LINKER:--wrap=xiaotai_cloud_service_online_stop
    LINKER:--wrap=xiaotai_clock_sync
    LINKER:--wrap=xiaotai_cloud_service_online_generation LINKER:--wrap=xiaotai_cloud_service_online_snapshot
    LINKER:--wrap=xiaotai_cloud_service_session_login_with_client_id LINKER:--wrap=cloud_login_step LINKER:--wrap=xiaotai_cloud_service_bind_receive
    LINKER:--wrap=xiaotai_cloud_service_session_destroy LINKER:--wrap=first_identity_install
    LINKER:--wrap=xiaotai_mem_free LINKER:--wrap=xiaotai_live_wipe LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_restart
    LINKER:--wrap=xiaotai_intent_post LINKER:--wrap=xiaotai_task_exit
    LINKER:--wrap=xiaotai_task_create LINKER:--wrap=xiaotai_mem_has_external
    LINKER:--wrap=xiaotai_kv_backend_commit LINKER:--wrap=xiaotai_media_request_key
    LINKER:--wrap=xiaotai_cloud_service_session_create)
add_test(NAME cloud_live_start_board_id COMMAND cloud_live_start_board_id issue_160_p1_3)
set_tests_properties(cloud_live_start_board_id PROPERTIES LABELS cloud TIMEOUT 30)

# Startup of a product that keeps the binding of its earlier firmware. The
# assembly is compiled into each test because the product sets its definitions;
# the second target builds the same sources without them.
foreach(layout legacy default)
    xiaotai_host_test(cloud_live_start_${layout}_identity SOURCES live_start_legacy_identity_test.c ${live_sources}
        LINK xiaotai_cloud xiaotai_desk xiaotai_identity xiaotai_media xiaotai_framework xiaotai_at
        INCLUDE_ONLY xiaotai_hal TIMEOUT 60)
    target_include_directories(cloud_live_start_${layout}_identity PRIVATE ../assembly ../src
        ../../../net/include ../../../app/status_panel/include ../../../app/desk_console/include)
    target_link_options(cloud_live_start_${layout}_identity PRIVATE LINKER:--wrap=xiaotai_mqtt_create
        LINKER:--wrap=xiaotai_mqtt_create_with_options LINKER:--wrap=xiaotai_mqtt_subscribe
        LINKER:--wrap=xiaotai_cloud_service_session_login_with_client_id)
endforeach()
target_compile_definitions(cloud_live_start_legacy_identity PRIVATE
    XIAOTAI_LIVE_LEGACY_IDENTITY_SPACE="oldfw"
    XIAOTAI_LIVE_LEGACY_FINGERPRINT=XIAOTAI_FINGERPRINT_LOWER_COLON
    XIAOTAI_LIVE_LEGACY_CLIENT_PREFIX="mini")

# Same deployed model and three-part firmware version, with and without OTA.
foreach(variant profile_model ota_profile)
    set(profile_target cloud_live_start_${variant})
    add_executable(${profile_target} ${live_sources} live_start_test.c)
    target_compile_options(${profile_target} PRIVATE -UNDEBUG)
    foreach(property COMPILE_DEFINITIONS INCLUDE_DIRECTORIES LINK_LIBRARIES LINK_OPTIONS)
        get_target_property(value cloud_live_start_board_id ${property})
        set_property(TARGET ${profile_target} PROPERTY ${property} "${value}")
    endforeach()
    target_compile_definitions(${profile_target} PRIVATE XIAOTAI_PROFILE_MODEL="deployed-model" TEST_STABLE_VERSION=1)
    target_link_options(${profile_target} PRIVATE LINKER:--wrap=xiaotai_firmware LINKER:--wrap=xiaotai_live_register)
    add_test(NAME cloud_live_start_${variant} COMMAND ${profile_target} issue_160_p1_3)
    set_tests_properties(${profile_target} PROPERTIES LABELS cloud TIMEOUT 30)
endforeach()
target_compile_definitions(cloud_live_start_ota_profile PRIVATE XIAOTAI_LIVE_OTA_BUILD=42)
target_link_libraries(cloud_live_start_ota_profile PRIVATE xiaotai_hal)
target_link_options(cloud_live_start_ota_profile PRIVATE LINKER:--wrap=xiaotai_hal_ota_writer)
add_test(NAME cloud_live_start_panel_caps COMMAND cloud_live_start_ota_profile panel_caps)
set_tests_properties(cloud_live_start_panel_caps PROPERTIES LABELS cloud TIMEOUT 45)

# Exercise the product overrides through the online worker and real clock port.
set(XIAOTAI_LIVE_NTP_PRIMARY "time.test")
set(XIAOTAI_LIVE_NTP_SECONDARY "backup.test")
set(XIAOTAI_LIVE_TIMEZONE "UTC0")
xiaotai_live_clock_config(cloud_live_start_board_id)
target_compile_definitions(cloud_live_start_board_id PRIVATE TEST_CLOCK_OVERRIDE=1)
foreach(variant profile_model board_id)
    set(target cloud_live_start_${variant})
    target_compile_definitions(${target} PRIVATE TEST_CLOCK_CONFIG=1)
    target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_clock_init)
    add_test(NAME cloud_live_start_${variant}_clock COMMAND ${target} p0_4)
    set_tests_properties(cloud_live_start_${variant}_clock PROPERTIES LABELS cloud TIMEOUT 30)
endforeach()

add_test(NAME cloud_clock_bounds COMMAND "${CMAKE_COMMAND}"
    "-DCC=${CMAKE_C_COMPILER}"
    "-DINCLUDES=$<TARGET_PROPERTY:xiaotai_live_start,INCLUDE_DIRECTORIES>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/clock_bounds.cmake")
set_tests_properties(cloud_clock_bounds PROPERTIES LABELS cloud TIMEOUT 30)

xiaotai_host_test(cloud_station_service SOURCES station_service_test.c ../station/live_station.c
    INCLUDE ../station INCLUDE_ONLY xiaotai_live_start)
target_compile_definitions(cloud_station_service PRIVATE XIAOTAI_LIVE_LOCAL_UI=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
xiaotai_host_test(cloud_process_lifecycle SOURCES process_lifecycle_test.c ../assembly/live_process.c
    INCLUDE ../assembly ../../desk/companion INCLUDE_ONLY xiaotai_live_start)

# Compile only. Offline builds need no cloud startup symbols.
if(XIAOTAI_HOST_SANITIZE)
    set(cloud_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/core/cloud/include"
        "-I${XIAOTAI_ROOT}/net/api/include"
        "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "-I${XIAOTAI_ROOT}/port/host/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/cloud_live_contract_test.c")
    add_test(NAME cloud_live_contract_c11 COMMAND ${CMAKE_C_COMPILER} -std=c11 ${cloud_contract_flags})
    add_test(NAME cloud_live_contract_cpp17 COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${cloud_contract_flags})
    add_test(NAME cloud_live_contract_cpp20 COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -x c++ ${cloud_contract_flags})
    set_tests_properties(cloud_live_contract_c11 cloud_live_contract_cpp17 cloud_live_contract_cpp20
                         PROPERTIES LABELS "cloud;headers" TIMEOUT 30)
endif()
