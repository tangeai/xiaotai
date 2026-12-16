# SPDX-License-Identifier: MIT
# L5 port: public headers in include/, shared logic in common/, one directory per
# system backend. 3.0 builds the host backend here; the ESP-IDF backend moves in
# with the first board sample (it can only be verified by an ESP-IDF build).
if(ESP_PLATFORM)
    message(FATAL_ERROR "port/: the ESP-IDF backend has not moved to 3.0 yet")
endif()

set(port_common common/clock_gate.c common/clock_ntp.c common/console_text.c common/http_rules.c
    common/kv_worker.c common/mqtt_config.c common/log_gate.c common/log_store.c)
set(port_host host/os.c host/mem.c host/sys.c host/diag.c host/kv_memory.c host/digest.c
    host/clock.c host/console.c host/http.c host/mqtt.c host/scratch.c)
find_package(Threads REQUIRED)
function(xiaotai_port_host_library name)
    add_library(${name} STATIC ${port_host} ${port_common} ${ARGN})
    target_include_directories(${name} PUBLIC include host/include PRIVATE common)
    target_compile_definitions(${name} PRIVATE XIAOTAI_CLOCK_TEST_CONTROLS=1)
    target_link_libraries(${name} PUBLIC Threads::Threads)
    target_compile_features(${name} PUBLIC c_std_11)
endfunction()
xiaotai_port_host_library(xiaotai_port)
# The same port with event bits built from a critical section and polling
# (common/events_fallback.c), for systems without a native event group.
xiaotai_port_host_library(xiaotai_port_events_fallback common/events_fallback.c)
target_compile_definitions(xiaotai_port_events_fallback PRIVATE XIAOTAI_PORT_EVENTS_FALLBACK=1)

if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
