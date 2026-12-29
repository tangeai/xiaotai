# SPDX-License-Identifier: MIT
# XiaoTai network engine: the link state machine with its retry policy, the
# stored credentials and history, provisioning (one setup access point with one
# page and one captive name server, one serial path), the maintenance gate and
# the diagnostics; the same for every product. It drives a driver per network
# kind (include/xiaotai/net_driver.h) and the bring-up hooks of the board's
# network part.
#
# Implemented (portable, both branches share the list):
#   src/net.c        lifecycle, worker, queue, deadlines, call slot, bring-up
#   src/state.c      snapshots, counters, address generation, gate storage
#   src/config.c     product configuration: checks and defaults
#   src/drivers.c    driver registry and binding
#   src/link.c src/backoff.c  live link state and retry policy
#   src/maintenance.c        configuration leases and orderly restart request
#   src/store.c src/history.c src/scan.c  credentials and network list
#   src/provision.c  provisioning admission, verification and durable commit
#   src/trace.c src/probe.c src/trace_at.c  packet path and bounded local probe
# Internal headers: src/internal.h (units and their interfaces),
# src/net_platform.h (the platform seam; esp-idf/ and host/ implement it).
#
# Host tests supply in-memory HTTP and UDP ports; ordinary net tests keep
# their explicitly registered providers.
set(sources src/net.c src/state.c src/live_network.c src/config.c src/drivers.c src/wifi_policy.c src/dns_fallback.c
            src/link.c src/backoff.c src/maintenance.c src/store.c src/history.c src/scan.c src/provision.c
            src/trace.c src/probe.c src/trace_at.c src/coprocessor.c src/companion_at.c
            src/serial.c src/serial_forget.c src/diagnostics.c)
set(requires xiaotai_port xiaotai_framework xiaotai_hal xiaotai_eventlog xiaotai_at)
set(portal src/captive_dns.c src/portal.c src/portal_json.c)
if(ESP_PLATFORM)
    set(native esp-idf/wifi_driver.c esp-idf/udp.c esp-idf/probe.c)
    set(private esp_wifi esp_netif esp_event lwip)
    if(CONFIG_XIAOTAI_NET_PATTERN_PROBE)
        list(APPEND sources src/probe_v2.c)
    endif()
    # Only the V3 entry can select these hooks, after removal of the old wrappers.
    if(XIAOTAI_PORT_V3_PRODUCT AND CONFIG_XIAOTAI_NET_PATH_TRACE)
        set(trace_wrap ON)
        list(APPEND native esp-idf/trace_wrap.c)
    endif()
    if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_XIAOTAI_NET_PROVISION_PORTAL)
        list(APPEND private esp_http_server)
    endif()
    if(CONFIG_XIAOTAI_NET_PROVISION_PORTAL)
        list(APPEND sources ${portal})
        list(APPEND native esp-idf/portal_server.c esp-idf/page.c)
    endif()
    idf_component_register(SRCS ${sources} ${native}
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "src"
                           REQUIRES ${requires}
                           PRIV_REQUIRES ${private})
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        idf_build_get_property(project_dir PROJECT_DIR)
        set(branding_header "${project_dir}/generated/xiaotai_product_policy_gen.h")
        if(EXISTS "${branding_header}")
            target_compile_definitions(${COMPONENT_LIB} PRIVATE
                XIAOTAI_BRANDING_POLICY_HEADER="${branding_header}")
        endif()
    endif()
    # Set by a board whose firmware before 3.0 kept its network elsewhere
    # (migration.legacy_storage.wifi in board.json).
    if(XIAOTAI_LEGACY_WIFI_SPACE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
                                   XIAOTAI_NET_LIVE_IMPORT_SPACE="${XIAOTAI_LEGACY_WIFI_SPACE}")
    endif()
    if(trace_wrap)
        target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=esp_netif_receive"
            "LINKER:--wrap=lwip_recvfrom" "LINKER:--wrap=lwip_socket" "LINKER:--wrap=lwip_close")
    endif()
    # The engine logs that an address was obtained, never which (src/state.c);
    # the platform's own IP-event handler prints the address, mask and gateway
    # at INFO. Hold that one source at WARN whatever the project's log level.
    idf_component_get_property(netif_dir esp_netif COMPONENT_DIR)
    idf_component_get_property(netif_lib esp_netif COMPONENT_LIB)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND TARGET "${netif_lib}" AND EXISTS "${netif_dir}/esp_netif_handlers.c")
        set_property(SOURCE "${netif_dir}/esp_netif_handlers.c" TARGET_DIRECTORY ${netif_lib} APPEND
                     PROPERTY COMPILE_DEFINITIONS "LOG_LOCAL_LEVEL=ESP_LOG_WARN")
    endif()
    if(CONFIG_XIAOTAI_NET_PROVISION_PORTAL)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_NET_PORTAL_BUILTIN=1)
        target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/web/setup.html" BINARY)
    endif()
    return()
endif()

# Embed the same byte stream in the native component and its socket tests.
function(net_setup_page)
    set(page "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/web/setup.html")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${page}")
    file(READ "${page}" bytes HEX)
    string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/setup_bytes.inc" "${bytes}\n")
endfunction()

if(COMMAND armino_component_register OR XIAOTAI_PLATFORM STREQUAL "beken" OR CONFIG_SOC_BK7258)
    net_setup_page()
    set(native beken/wifi_driver.c beken/udp.c beken/portal_server.c beken/page.c beken/trace.c beken/probe.c)
    if(CONFIG_XIAOTAI_NET_PATTERN_PROBE)
        list(APPEND sources src/probe_v2.c)
    endif()
    if(COMMAND armino_component_register)
        armino_component_register(SRCS ${sources} ${portal} ${native} INCLUDE_DIRS include
                                  PRIV_INCLUDE_DIRS src "${CMAKE_CURRENT_BINARY_DIR}"
                                  REQUIRES ${requires} PRIV_REQUIRES bk_common bk_wifi_driver bk_wifi bk_netif lwip_intf_v2_1)
        set(net_lib ${COMPONENT_LIB})
    else()
        add_library(xiaotai_net STATIC ${sources} ${portal} ${native})
        target_include_directories(xiaotai_net PUBLIC include PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}")
        target_link_libraries(xiaotai_net PUBLIC ${requires})
        set(net_lib xiaotai_net)
    endif()
    set(branding_header "${XIAOTAI_GENERATED_DIR}/xiaotai_product_policy_gen.h")
    if(XIAOTAI_GENERATED_DIR AND EXISTS "${branding_header}")
        target_compile_definitions(${net_lib} PRIVATE
            XIAOTAI_BRANDING_POLICY_HEADER="${branding_header}")
    endif()
    target_compile_definitions(${net_lib} PRIVATE XIAOTAI_NET_PORTAL_BUILTIN=1)
    return()
endif()

# Host build (tests/host; helpers in tests/host/xiaotai_host.cmake).
xiaotai_host_require(${requires})
add_library(xiaotai_net STATIC ${sources} ${portal} host/net_host.c host/probe.c)
target_include_directories(xiaotai_net PUBLIC include host/include PRIVATE src)
target_link_libraries(xiaotai_net PUBLIC ${requires})
target_compile_features(xiaotai_net PUBLIC c_std_11)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
    add_subdirectory(esp-idf/tests)
endif()
