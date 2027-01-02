# SPDX-License-Identifier: MIT
xiaotai_host_test(net_cloud_hw_ctrl SOURCES cloud_hw_ctrl_test.c LINK xiaotai_api)
xiaotai_host_test(net_cloud_hw_ctrl_contract SOURCES cloud_hw_ctrl_contract_test.c
    INCLUDE_ONLY xiaotai_api xiaotai_framework xiaotai_port)
set_target_properties(net_cloud_hw_ctrl_contract PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_options(net_cloud_hw_ctrl_contract PRIVATE -pedantic-errors -Wall -Wextra -Werror)
if(XIAOTAI_HOST_SANITIZE)
    foreach(std IN ITEMS 17 20)
        add_test(NAME net_cloud_hw_ctrl_contract_cpp${std}
            COMMAND ${CMAKE_CXX_COMPILER} -std=c++${std} -x c++ -pedantic-errors -Wall -Wextra -Werror
                -fsyntax-only "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/port/include"
                "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/host/include"
                "${CMAKE_CURRENT_SOURCE_DIR}/cloud_hw_ctrl_contract_test.c")
        set_tests_properties(net_cloud_hw_ctrl_contract_cpp${std} PROPERTIES LABELS xiaotai_api TIMEOUT 30)
    endforeach()

    set(net_cloud_ai_sound_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/cloud_ai_sound_contract_test.c")
    add_test(NAME net_cloud_ai_sound_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${net_cloud_ai_sound_contract_flags})
    add_test(NAME net_cloud_ai_sound_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${net_cloud_ai_sound_contract_flags})
    add_test(NAME net_cloud_ai_sound_contract_cpp20
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -x c++ ${net_cloud_ai_sound_contract_flags})
    set_tests_properties(net_cloud_ai_sound_contract_c11 net_cloud_ai_sound_contract_cpp17
                         net_cloud_ai_sound_contract_cpp20 PROPERTIES LABELS "xiaotai_api" TIMEOUT 30)

    set(net_call_modes_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/call_modes_contract_test.c")
    add_test(NAME net_call_modes_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${net_call_modes_contract_flags})
    add_test(NAME net_call_modes_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${net_call_modes_contract_flags})
    add_test(NAME net_call_modes_contract_cpp20
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -x c++ ${net_call_modes_contract_flags})
    set_tests_properties(net_call_modes_contract_c11 net_call_modes_contract_cpp17
                         net_call_modes_contract_cpp20 PROPERTIES LABELS "xiaotai_api" TIMEOUT 30)

    set(cloud_service_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/cloud_service_contract_test.c")
    add_test(NAME net_cloud_service_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${cloud_service_contract_flags})
    add_test(NAME net_cloud_service_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${cloud_service_contract_flags})
    set_tests_properties(net_cloud_service_contract_c11 net_cloud_service_contract_cpp17
                         PROPERTIES LABELS "xiaotai_api" TIMEOUT 30)
    set(cloud_ota_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/cloud_ota_contract_test.c")
    add_test(NAME net_cloud_ota_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${cloud_ota_contract_flags})
    add_test(NAME net_cloud_ota_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${cloud_ota_contract_flags})
    set_tests_properties(net_cloud_ota_contract_c11 net_cloud_ota_contract_cpp17
                         PROPERTIES LABELS "xiaotai_api" TIMEOUT 30)
endif()
xiaotai_host_test(api SOURCES api_test.c LINK xiaotai_api)
xiaotai_host_test(net_contacts_sync SOURCES contacts_sync_test.c LINK xiaotai_api pthread TIMEOUT 20)
target_link_options(net_contacts_sync PRIVATE LINKER:--wrap=xiaotai_mqtt_create
    LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_time_us)
xiaotai_host_test(net_cloud_call_end SOURCES cloud_call_access_test.c LINK xiaotai_api)
target_link_options(net_cloud_call_end PRIVATE LINKER:--wrap=xiaotai_clock_synced)
if(TEST net_cloud_call_end)
    set_tests_properties(net_cloud_call_end PROPERTIES FAIL_REGULAR_EXPRESSION "END .*http_status=200 code=40400 transport=")
    add_test(NAME net_cloud_ai_access COMMAND net_cloud_call_end access)
    set_tests_properties(net_cloud_ai_access PROPERTIES LABELS api TIMEOUT 10)
endif()
xiaotai_host_test(net_cloud_unbind SOURCES cloud_unbind_test.c ../src/cloud_recognition.c
    ../src/recognition_json.c LINK xiaotai_api)
target_compile_definitions(net_cloud_unbind PRIVATE XIAOTAI_CLOUD_RECOGNITION=1)
target_link_options(net_cloud_unbind PRIVATE LINKER:--wrap=xiaotai_mqtt_create LINKER:--wrap=presence_create_receiver
    LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_clock_synced)
xiaotai_host_test(api_stack STACK SOURCES api_stack_test.c LINK xiaotai_api)
target_compile_definitions(api_stack PRIVATE API_STACK=1)
xiaotai_host_test(api_scratch SOURCES api_stack_test.c LINK xiaotai_api)
target_link_options(api_scratch PRIVATE LINKER:--wrap=xiaotai_mem_alloc LINKER:--wrap=xiaotai_mem_free)
xiaotai_host_test(net_ota_offer SOURCES cloud_ota_offer_test.c ../src/cloud_ota_offer.c
    LINK xiaotai_json INCLUDE_ONLY xiaotai_api xiaotai_port)
foreach(suffix "" "_no_config")
    xiaotai_host_test(net_cloud_ota${suffix} SOURCES cloud_ota_test.c ../src/cloud_service.c ../src/cloud_ota.c
        ../src/cloud_ota_http.c ../src/cloud_ota_offer.c LINK xiaotai_api pthread)
    target_compile_definitions(net_cloud_ota${suffix} PRIVATE XIAOTAI_CLOUD_OTA=1)
endforeach()
target_compile_definitions(net_cloud_ota_no_config PRIVATE TEST_OTA_NO_CONFIG=1)
target_link_options(net_cloud_ota PRIVATE LINKER:--wrap=xiaotai_delay_ms)
target_compile_definitions(net_cloud_ota PRIVATE TEST_CANCEL_WAIT=1
    XIAOTAI_OTA_DEVICE_ORIGIN="https://device.test")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(net_cloud_ota PRIVATE OTA_WRAP_CREATE=1)
    target_link_options(net_cloud_ota PRIVATE -Wl,--wrap=xiaotai_http_create)
endif()
xiaotai_host_test(net_recognition SOURCES recognition_test.c ../src/cloud_recognition.c
    ../src/recognition_json.c LINK xiaotai_api)
target_compile_definitions(net_recognition PRIVATE XIAOTAI_CLOUD_RECOGNITION=1)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Exercise concurrent cancellation at the parse/return boundary without
    # a hook or timing dependency in any production source.
    target_compile_definitions(net_recognition PRIVATE REC_LINK_WRAP=1)
    target_link_options(net_recognition PRIVATE -Wl,--wrap=rec_parse_response)
endif()
set(rtc_sources ../src/cloud_rtc.c ../src/cloud_rtc_bridge.c)
set_source_files_properties(${rtc_sources} PROPERTIES COMPILE_DEFINITIONS XIAOTAI_RTC_SEPARATE_BRIDGE=1)
# Only the bridge and its tests need the frame declarations.
set_source_files_properties(cloud_media_bridge_contract.c cloud_extension_test.c cloud_packet_replay.c
    ${rtc_sources} PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/media/include")
# Exercise the production RTC owner with the host fake in place of the SDK.
add_library(cloud_rx_fixture OBJECT ${rtc_sources} ../../rtc/tirtc/src/rtc_tirtc.c
    ../../rtc/tirtc/tests/fake/fake_tirtc.c)
target_include_directories(cloud_rx_fixture PRIVATE ../../rtc/tirtc/include ../../rtc/tirtc/tests/fake)
target_link_libraries(cloud_rx_fixture PRIVATE xiaotai_api xiaotai_rtc)
target_compile_definitions(cloud_rx_fixture PRIVATE XIAOTAI_CLOUD_TIRTC=1 FAKE_TIRTC_LISTEN_ONLY)

xiaotai_host_test(net_cloud_whip SOURCES cloud_whip_test.c ../../rtc/tirtc/tests/whip_replay.c
    LINK cloud_rx_fixture xiaotai_api INCLUDE ../src ../../rtc/tirtc/tests/fake)
target_link_options(net_cloud_whip PRIVATE LINKER:--wrap=xiaotai_time_us
    LINKER:--wrap=xiaotai_signal_take LINKER:--wrap=xiaotai_event_emit)
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME net_cloud_whip_retry COMMAND net_cloud_whip retry)
    set_tests_properties(net_cloud_whip_retry PROPERTIES LABELS xiaotai_api TIMEOUT 15)
endif()

xiaotai_host_test(net_cloud_bind_expiry SOURCES cloud_bind_expiry_test.c LINK xiaotai_api)
target_link_options(net_cloud_bind_expiry PRIVATE LINKER:--wrap=xiaotai_clock_synced
    LINKER:--wrap=xiaotai_clock_unix_ms LINKER:--wrap=xiaotai_time_us)

xiaotai_host_test(cloud_service SOURCES cloud_service_test.c cloud_extension_test.c
    cloud_control_contract.c cloud_media_bridge_contract.c
    ../src/cloud_binding.c ../src/cloud_requests.c ${rtc_sources} LINK xiaotai_api)
target_compile_definitions(cloud_service PRIVATE CLOUD_INTERLEAVING_TEST XIAOTAI_CLOUD_TIRTC=1)
target_link_options(cloud_service PRIVATE
    LINKER:--wrap=xiaotai_json_parse
    LINKER:--wrap=xiaotai_signal_take LINKER:--wrap=xiaotai_time_us
    LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_presence_stats
    LINKER:--wrap=xiaotai_presence_stop LINKER:--wrap=xiaotai_presence_destroy
    LINKER:--wrap=xiaotai_random LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms
    LINKER:--wrap=xiaotai_mqtt_create_with_options LINKER:--wrap=xiaotai_mqtt_publish
    LINKER:--wrap=xiaotai_mqtt_subscribe LINKER:--wrap=xiaotai_mqtt_wait_stopped
    LINKER:--wrap=xiaotai_mqtt_request_stop LINKER:--wrap=xiaotai_mqtt_create
    LINKER:--wrap=xiaotai_task_create
    LINKER:--wrap=xiaotai_mem_calloc LINKER:--wrap=xiaotai_mem_alloc
    LINKER:--wrap=xiaotai_mem_has_external LINKER:--wrap=xiaotai_mem_free)
if(TEST cloud_service)
    add_test(NAME net_cloud_send_end COMMAND cloud_service extension send_end)
    set_tests_properties(net_cloud_send_end PROPERTIES TIMEOUT 15 LABELS xiaotai_api)
endif()
add_test(NAME net_cloud_online_wake COMMAND cloud_service online_wake)
set_tests_properties(net_cloud_online_wake PROPERTIES TIMEOUT 15 LABELS xiaotai_api)
target_include_directories(cloud_service PRIVATE ../../rtc/include ../../rtc/tirtc/include)

set_source_files_properties(live_pump_test.c ../src/live_pump.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/media/include")
function(test_live_pump target api)
    xiaotai_host_test(${target} SOURCES live_pump_test.c rtc_end_fake.c
        ${rtc_sources} ../src/live_pump.c LINK ${api} INCLUDE_ONLY xiaotai_hal)
    target_compile_definitions(${target} PRIVATE LIVE_PUMP_INTERLEAVING_TEST XIAOTAI_CLOUD_TIRTC=1)
    target_link_options(${target} PRIVATE
        LINKER:--wrap=xiaotai_delay_ms
        LINKER:--wrap=xiaotai_media_take LINKER:--wrap=xiaotai_media_submit
        LINKER:--wrap=xiaotai_task_create
        LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms
        LINKER:--wrap=xiaotai_random)
    target_include_directories(${target} PRIVATE ../src ../../rtc/include ../../rtc/tirtc/include)
endfunction()
test_live_pump(net_live_pump xiaotai_api)

# Opt in only for this replay. The cloud_service and net_live_pump targets
# continue to exercise the default bridge without any extra staging.
xiaotai_host_test(net_cloud_packet SOURCES cloud_packet_test.c cloud_packet_replay.c
    ${rtc_sources} LINK xiaotai_api)
target_compile_definitions(net_cloud_packet PRIVATE XIAOTAI_CLOUD_TIRTC=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
target_include_directories(net_cloud_packet PRIVATE ../../rtc/include ../../rtc/tirtc/include)
target_link_options(net_cloud_packet PRIVATE
    LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms LINKER:--wrap=xiaotai_random)
add_test(NAME net_cloud_packet_inline COMMAND net_cloud_packet inline)
add_test(NAME net_cloud_packet_send COMMAND net_cloud_packet send)
set_tests_properties(net_cloud_packet_inline net_cloud_packet_send PROPERTIES LABELS "xiaotai_api" TIMEOUT 30)

xiaotai_host_test(net_link_contract SOURCES net_link_contract_test.c INCLUDE_ONLY xiaotai_api xiaotai_port)
set_target_properties(net_link_contract PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
target_compile_options(net_link_contract PRIVATE -pedantic-errors -Wall -Wextra -Werror)
if(XIAOTAI_HOST_SANITIZE)
    foreach(std c++17 c++20)
        add_custom_command(TARGET net_link_contract PRE_LINK
            COMMAND ${CMAKE_CXX_COMPILER} -std=${std} -x c++ -pedantic-errors -Wall -Wextra -Werror
                    -fsyntax-only "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/port/include"
                    "${CMAKE_CURRENT_SOURCE_DIR}/net_link_contract_test.c"
            VERBATIM)
    endforeach()
endif()

xiaotai_host_test(net_link_snapshot SOURCES net_link_snapshot_test.c LINK xiaotai_api)
xiaotai_host_test(net_link_stub SOURCES net_link_snapshot_test.c ../src/net_link_stub.c
                  INCLUDE_ONLY xiaotai_api xiaotai_port)
target_compile_definitions(net_link_stub PRIVATE XIAOTAI_API_WITHOUT_NET=1)

xiaotai_host_test(net_bind_tts_c11 SOURCES bind_tts_contract.c INCLUDE_ONLY xiaotai_api xiaotai_port)
xiaotai_host_test(net_bind_tts_cpp17 SOURCES bind_tts_contract.cpp INCLUDE_ONLY xiaotai_api xiaotai_port)
xiaotai_host_test(net_bind_tts_cpp20 SOURCES bind_tts_contract.cpp INCLUDE_ONLY xiaotai_api xiaotai_port)
set_target_properties(net_bind_tts_c11 PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
set_target_properties(net_bind_tts_cpp17 PROPERTIES CXX_STANDARD 17)
set_target_properties(net_bind_tts_cpp20 PROPERTIES CXX_STANDARD 20)
foreach(target net_bind_tts_c11 net_bind_tts_cpp17 net_bind_tts_cpp20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -pedantic-errors -Wall -Wextra -Werror)
endforeach()

xiaotai_host_test(net_cloud_ai_wire SOURCES cloud_ai_wire_test.c LINK xiaotai_api pthread)

xiaotai_host_test(net_bind_tts SOURCES bind_tts_test.c LINK xiaotai_api pthread)
target_link_options(net_bind_tts PRIVATE LINKER:--wrap=xiaotai_mqtt_subscribe)

# Compile the actual component sources in isolation. Linking xiaotai_api as a
# fallback here would hide missing definitions in a pruned variant.
if(XIAOTAI_HOST_SANITIZE)
    set(feature_sources ${api_sources})
    list(TRANSFORM feature_sources PREPEND "../")
    get_target_property(feature_deps xiaotai_api LINK_LIBRARIES)
    get_target_property(feature_dirs xiaotai_api INCLUDE_DIRECTORIES)
    # CALL, WECHAT, AI_TALK, ROOM, VIDEO_CALL, LIVE_VIEW
    function(test_api_features bits)
        set(target net_api_features_${bits})
        add_library(${target}_lib STATIC ${feature_sources})
        target_link_libraries(${target}_lib PUBLIC ${feature_deps})
        target_include_directories(${target}_lib PUBLIC ../include PRIVATE ${feature_dirs})
        target_compile_definitions(${target}_lib PRIVATE XIAOTAI_RTC_SEPARATE_BRIDGE=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
        xiaotai_host_test(${target} SOURCES feature_test.c LINK ${target}_lib)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # The RTC replay also includes the session's inline strnlen validation.
            target_compile_definitions(${target}_lib PRIVATE _POSIX_C_SOURCE=200809L)
            target_compile_definitions(${target} PRIVATE _POSIX_C_SOURCE=200809L)
        endif()
        set_target_properties(${target} ${target}_lib PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
        target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms)
        set(index 0)
        foreach(feature CALL WECHAT AI_TALK ROOM VIDEO_CALL LIVE_VIEW)
            string(SUBSTRING "${bits}" ${index} 1 bit)
            set(XIAOTAI_FEATURE_${feature} ${bit})
            target_compile_definitions(${target} PRIVATE XIAOTAI_FEATURE_${feature}=${bit})
            math(EXPR index "${index} + 1")
        endforeach()
        cloud_feature_options(${target}_lib)
        if(bits STREQUAL "000000" OR bits STREQUAL "111111")
            set(replay net_hw_ctrl_${bits})
            xiaotai_host_test(net_hw_ctrl_${bits} SOURCES cloud_hw_ctrl_replay.c rtc_end_fake.c ${rtc_sources} LINK ${target}_lib)
            cloud_feature_options(${replay})
            if(bits STREQUAL "000000")
                add_test(NAME net_hw_ctrl_unsubscribed COMMAND ${replay} unsubscribed)
                add_test(NAME net_hw_ctrl_early_end COMMAND ${replay} early_end)
                add_test(NAME net_hw_ctrl_poll_end COMMAND ${replay} poll_end)
                set_tests_properties(net_hw_ctrl_unsubscribed net_hw_ctrl_early_end net_hw_ctrl_poll_end
                                     PROPERTIES LABELS xiaotai_api TIMEOUT 15)
            endif()
            target_compile_definitions(${replay} PRIVATE XIAOTAI_CLOUD_TIRTC=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
            target_include_directories(${replay} PRIVATE ../../rtc/include ../../rtc/tirtc/include)
            target_link_options(${replay} PRIVATE LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms)
        endif()
        if(bits STREQUAL "010000")
            target_include_directories(${target} PRIVATE ../src ${feature_dirs})
            target_compile_definitions(${target} PRIVATE WECHAT_RTC_REPLAY=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
            target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_event_emit)
        endif()
        if(bits STREQUAL "100000")
            test_live_pump(net_live_pump_audio ${target}_lib)
            cloud_feature_options(net_live_pump_audio)
            target_compile_definitions(net_live_pump_audio PRIVATE AUDIO_ONLY_REPLAY=1)
        endif()
        if(bits STREQUAL "001001")
            # LISTEN video uplink and AI DIAL without device or video calls.
            test_live_pump(net_live_pump_view ${target}_lib)
            cloud_feature_options(net_live_pump_view)
        endif()
    endfunction()
    foreach(bits 001000 111100 100010 111111 000001 000000 010000 000100 000010 101000 001001 100000)
        test_api_features(${bits})
    endforeach()
endif()

if(XIAOTAI_HOST_SANITIZE)
    xiaotai_host_test(net_ai_nodes SOURCES rtc_nodes_test.c rtc_end_fake.c ${rtc_sources} LINK xiaotai_api
        INCLUDE ../../rtc/include ../../rtc/tirtc/include ../../../core/media/include TIMEOUT 15)
    target_compile_definitions(net_ai_nodes PRIVATE XIAOTAI_CLOUD_TIRTC=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
    target_link_options(net_ai_nodes PRIVATE LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_clock_synced
        LINKER:--wrap=xiaotai_clock_unix_ms LINKER:--wrap=xiaotai_random)
    add_test(NAME net_room_nodes COMMAND net_ai_nodes room)
    set_tests_properties(net_room_nodes PROPERTIES LABELS xiaotai_api TIMEOUT 15)

    xiaotai_host_test(net_watch_revoke SOURCES watch_revoke_test.c rtc_end_fake.c ${rtc_sources} LINK xiaotai_api
        INCLUDE ../../rtc/include ../../rtc/tirtc/include TIMEOUT 20)
    target_compile_definitions(net_watch_revoke PRIVATE XIAOTAI_CLOUD_TIRTC=1)
    xiaotai_host_test(net_watch_revoke_disabled SOURCES watch_revoke_test.c LINK net_api_features_111100_lib
        INCLUDE ../../rtc/include ../../rtc/tirtc/include TIMEOUT 10)
    target_compile_definitions(net_watch_revoke_disabled PRIVATE TEST_VIEW_DISABLED=1)
    foreach(target net_watch_revoke net_watch_revoke_disabled)
        target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_mqtt_create
            LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_clock_synced)
    endforeach()
    add_test(NAME net_watch_revoke_profile COMMAND net_watch_revoke profile)
    set_tests_properties(net_watch_revoke_profile PROPERTIES LABELS api TIMEOUT 10)
endif()
