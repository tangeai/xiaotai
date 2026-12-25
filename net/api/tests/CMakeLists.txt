# SPDX-License-Identifier: MIT
xiaotai_host_test(api SOURCES api_test.c LINK xiaotai_api)
# Only the bridge and its tests need the frame declarations.
set_source_files_properties(cloud_media_bridge_contract.c cloud_extension_test.c ../src/cloud_rtc.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/media/include")
xiaotai_host_test(cloud_service SOURCES cloud_service_test.c cloud_extension_test.c
    cloud_control_contract.c cloud_media_bridge_contract.c
    ../src/cloud_binding.c ../src/cloud_requests.c ../src/cloud_rtc.c LINK xiaotai_api)
target_compile_definitions(cloud_service PRIVATE CLOUD_INTERLEAVING_TEST XIAOTAI_CLOUD_TIRTC=1)
target_link_options(cloud_service PRIVATE
    -Wl,--wrap=xiaotai_json_parse
    -Wl,--wrap=xiaotai_delay_ms -Wl,--wrap=xiaotai_time_us
    -Wl,--wrap=xiaotai_event_emit -Wl,--wrap=xiaotai_presence_stats
    -Wl,--wrap=xiaotai_presence_stop -Wl,--wrap=xiaotai_presence_destroy
    -Wl,--wrap=xiaotai_random -Wl,--wrap=xiaotai_clock_synced -Wl,--wrap=xiaotai_clock_unix_ms
    -Wl,--wrap=xiaotai_mqtt_create_with_options -Wl,--wrap=xiaotai_mqtt_publish
    -Wl,--wrap=xiaotai_mqtt_subscribe -Wl,--wrap=xiaotai_mqtt_wait_stopped
    -Wl,--wrap=xiaotai_mqtt_request_stop -Wl,--wrap=xiaotai_mqtt_create
    -Wl,--wrap=xiaotai_task_create)
target_include_directories(cloud_service PRIVATE ../../rtc/include ../../rtc/tirtc/include)

set_source_files_properties(live_pump_test.c ../src/live_pump.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/media/include")
xiaotai_host_test(net_live_pump SOURCES live_pump_test.c
    ../src/cloud_rtc.c ../src/live_pump.c LINK xiaotai_api INCLUDE_ONLY xiaotai_hal)
target_compile_definitions(net_live_pump PRIVATE LIVE_PUMP_INTERLEAVING_TEST XIAOTAI_CLOUD_TIRTC=1)
target_link_options(net_live_pump PRIVATE
    -Wl,--wrap=xiaotai_media_take -Wl,--wrap=xiaotai_media_submit
    -Wl,--wrap=xiaotai_task_create
    -Wl,--wrap=xiaotai_clock_synced -Wl,--wrap=xiaotai_clock_unix_ms
    -Wl,--wrap=xiaotai_random)
target_include_directories(net_live_pump PRIVATE ../src ../../rtc/include ../../rtc/tirtc/include)
