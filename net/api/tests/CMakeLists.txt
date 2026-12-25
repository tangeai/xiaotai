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
    LINKER:--wrap=xiaotai_json_parse
    LINKER:--wrap=xiaotai_delay_ms LINKER:--wrap=xiaotai_time_us
    LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_presence_stats
    LINKER:--wrap=xiaotai_presence_stop LINKER:--wrap=xiaotai_presence_destroy
    LINKER:--wrap=xiaotai_random LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms
    LINKER:--wrap=xiaotai_mqtt_create_with_options LINKER:--wrap=xiaotai_mqtt_publish
    LINKER:--wrap=xiaotai_mqtt_subscribe LINKER:--wrap=xiaotai_mqtt_wait_stopped
    LINKER:--wrap=xiaotai_mqtt_request_stop LINKER:--wrap=xiaotai_mqtt_create
    LINKER:--wrap=xiaotai_task_create
    LINKER:--wrap=xiaotai_mem_calloc LINKER:--wrap=xiaotai_mem_alloc)
target_include_directories(cloud_service PRIVATE ../../rtc/include ../../rtc/tirtc/include)

set_source_files_properties(live_pump_test.c ../src/live_pump.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/media/include")
xiaotai_host_test(net_live_pump SOURCES live_pump_test.c
    ../src/cloud_rtc.c ../src/live_pump.c LINK xiaotai_api INCLUDE_ONLY xiaotai_hal)
target_compile_definitions(net_live_pump PRIVATE LIVE_PUMP_INTERLEAVING_TEST XIAOTAI_CLOUD_TIRTC=1)
target_link_options(net_live_pump PRIVATE
    LINKER:--wrap=xiaotai_media_take LINKER:--wrap=xiaotai_media_submit
    LINKER:--wrap=xiaotai_task_create
    LINKER:--wrap=xiaotai_clock_synced LINKER:--wrap=xiaotai_clock_unix_ms
    LINKER:--wrap=xiaotai_random)
target_include_directories(net_live_pump PRIVATE ../src ../../rtc/include ../../rtc/tirtc/include)
