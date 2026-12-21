# SPDX-License-Identifier: MIT
xiaotai_host_test(api SOURCES api_test.c LINK xiaotai_api)
xiaotai_host_test(cloud_service SOURCES cloud_service_test.c ../src/cloud_binding.c ../src/cloud_requests.c LINK xiaotai_api)
target_compile_definitions(cloud_service PRIVATE CLOUD_INTERLEAVING_TEST)
target_link_options(cloud_service PRIVATE
    -Wl,--wrap=xiaotai_random -Wl,--wrap=xiaotai_clock_synced -Wl,--wrap=xiaotai_clock_unix_ms
    -Wl,--wrap=xiaotai_mqtt_create_with_options -Wl,--wrap=xiaotai_mqtt_publish
    -Wl,--wrap=xiaotai_mqtt_subscribe -Wl,--wrap=xiaotai_mqtt_wait_stopped
    -Wl,--wrap=xiaotai_mqtt_request_stop -Wl,--wrap=xiaotai_mqtt_create)
