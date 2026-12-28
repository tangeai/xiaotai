# SPDX-License-Identifier: MIT
if(XIAOTAI_HOST_SANITIZE)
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
add_test(NAME net_cloud_online_wake COMMAND cloud_service online_wake)
set_tests_properties(net_cloud_online_wake PROPERTIES TIMEOUT 15 LABELS xiaotai_api)
target_include_directories(cloud_service PRIVATE ../../rtc/include ../../rtc/tirtc/include)

set_source_files_properties(live_pump_test.c ../src/live_pump.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/media/include")
xiaotai_host_test(net_live_pump SOURCES live_pump_test.c
    ${rtc_sources} ../src/live_pump.c LINK xiaotai_api INCLUDE_ONLY xiaotai_hal)
target_compile_definitions(net_live_pump PRIVATE LIVE_PUMP_INTERLEAVING_TEST XIAOTAI_CLOUD_TIRTC=1)
target_link_options(net_live_pump PRIVATE
    LINKER:--wrap=xiaotai_delay_ms
    LINKER:--wrap=xiaotai_media_take LINKER:--wrap=xiaotai_media_submit
    LINKER:--wrap=xiaotai_task_create
    LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms
    LINKER:--wrap=xiaotai_random)
target_include_directories(net_live_pump PRIVATE ../src ../../rtc/include ../../rtc/tirtc/include)

# Opt in only for this replay. The cloud_service and net_live_pump targets
# continue to exercise the default bridge without any extra staging.
xiaotai_host_test(net_cloud_packet SOURCES cloud_packet_test.c cloud_packet_replay.c
    ${rtc_sources} LINK xiaotai_api)
target_compile_definitions(net_cloud_packet PRIVATE XIAOTAI_CLOUD_TIRTC=1 XIAOTAI_LIVE_PACKET_AUDIO=1)
target_include_directories(net_cloud_packet PRIVATE ../../rtc/include ../../rtc/tirtc/include)
target_link_options(net_cloud_packet PRIVATE
    LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms LINKER:--wrap=xiaotai_random)
add_test(NAME net_cloud_packet_inline COMMAND net_cloud_packet inline)
set_tests_properties(net_cloud_packet_inline PROPERTIES LABELS "xiaotai_api" TIMEOUT 30)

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
