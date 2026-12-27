# SPDX-License-Identifier: MIT
# Host tests of the ESP-IDF network sources (Wi-Fi driver, portal server,
# path trace), compiled against the stub SDK headers in *_idf/.
xiaotai_host_test(net_wifi_driver SOURCES wifi_driver_test.c ../wifi_driver.c
                  LINK xiaotai_net INCLUDE ../../src wifi_idf)
target_link_options(net_wifi_driver PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(net_wifi_worker SOURCES wifi_worker_test.c wifi_driver_test.c ../wifi_driver.c
                  LINK xiaotai_net INCLUDE ../../src wifi_idf)
target_compile_definitions(net_wifi_worker PRIVATE NW11_WORKER_TEST=1)
target_link_options(net_wifi_worker PRIVATE "LINKER:--wrap=xiaotai_time_us")
if(TEST net_wifi_worker)
    add_test(NAME net_wifi_worker_join_errors COMMAND net_wifi_worker join_errors)
    set_tests_properties(net_wifi_worker net_wifi_worker_join_errors
        PROPERTIES LABELS xiaotai_net TIMEOUT 15)
    if(NOT APPLE) # Apple ASan has no LeakSanitizer
        set_tests_properties(net_wifi_worker net_wifi_worker_join_errors
            PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1")
    endif()
endif()
foreach(family ipv6 ipv4)
    xiaotai_host_test(net_portal_platform_${family}
        SOURCES portal_platform_test.c ../portal_server.c ../udp.c ../page.c
        LINK xiaotai_port INCLUDE_ONLY xiaotai_net INCLUDE portal_idf ../../src)
endforeach()
target_compile_definitions(net_portal_platform_ipv6 PRIVATE CONFIG_LWIP_IPV6=1)
target_compile_definitions(net_portal_platform_ipv4 PRIVATE CONFIG_LWIP_IPV6=0)

xiaotai_host_test(net_trace_native SOURCES net_trace_native_test.c ../../src/probe.c ../../src/probe_v2.c
    ../probe.c ../trace_wrap.c
    INCLUDE_ONLY xiaotai_net INCLUDE trace_idf ../../src)
target_compile_definitions(net_trace_native PRIVATE CONFIG_XIAOTAI_NET_PATH_TRACE=1 CONFIG_XIAOTAI_NET_PATTERN_PROBE=1)

