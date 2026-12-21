# SPDX-License-Identifier: MIT
xiaotai_host_test(cloud SOURCES cloud_test.c LINK xiaotai_cloud)
# A blank board's binding end to end: code, grant, the identity stored and
# loaded again after a restart, the signed login.
xiaotai_host_require(xiaotai_identity xiaotai_framework)
xiaotai_host_test(cloud_onboard SOURCES onboard_chain_test.c LINK xiaotai_cloud xiaotai_identity xiaotai_framework)

# Exercise the real cloud service, replacing only the host's external peers.
xiaotai_host_test(cloud_first_bind SOURCES first_bind_test.c LINK xiaotai_cloud xiaotai_identity)
target_link_options(cloud_first_bind PRIVATE
    -Wl,--wrap=xiaotai_kv_backend_commit -Wl,--wrap=xiaotai_kv_get_str
    -Wl,--wrap=xiaotai_clock_synced -Wl,--wrap=xiaotai_mqtt_create_with_options
    -Wl,--wrap=xiaotai_mqtt_wait_stopped -Wl,--wrap=xiaotai_mqtt_subscribe -Wl,--wrap=xiaotai_mqtt_publish)

# Only the integration fixtures assemble both components.
get_target_property(cloud_root xiaotai_cloud SOURCE_DIR)
target_include_directories(cloud_first_bind PRIVATE "${cloud_root}/src")
get_target_property(identity_root xiaotai_identity SOURCE_DIR)
foreach(target cloud_onboard cloud_first_bind)
    target_include_directories(${target} PRIVATE "${identity_root}/src")
endforeach()
