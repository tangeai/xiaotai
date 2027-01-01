# SPDX-License-Identifier: MIT
# Host unit tests for port/beken/ compiled against minimal mock Armino headers
# in mock_armino/. Exercises capability discovery, SPI/D4 QSPI1, default
# controller 2 (SIM_I2C1 GPIO42/43) I2C + camera SCCB shared mutex & close
# rollback, camera error-frame drop, H.264 IDR keyframe, GPIO dual-edge IRQ,
# PWM, display stride/overflow, PCM timeout, codec, EasyFlash KV, runtime/Wi-Fi,
# OS mutex timeout, and loopback HTTP/MQTT/TLS/clock.

if(APPLE)
    # Expose BSD socket flags and loopback constants in the lwIP mocks.
    set_source_files_properties(../http.c beken_net_test.c beken_default_ca_test.c
        PROPERTIES COMPILE_DEFINITIONS _DARWIN_C_SOURCE)
endif()

xiaotai_host_test(port_beken_chip_bus
    SOURCES
        beken_chip_bus_test.c
        ../chip_bk.c
        ../i2c_lock.c
        ../bus_bk.c
        ../pins_bk.c
        ../camera.c
        ../display.c
        ../pcm.c
        ../codec.c
        ../../common/bus.c
        ../../host/os.c
        ../../host/mem.c
        ../../tests/chip_suite.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common ../../tests ../../host/include)
target_compile_definitions(port_beken_chip_bus PRIVATE
    XIAOTAI_BEKEN_HOST_TEST=1
    XIAOTAI_BK_DISABLE_DEFAULT_CA=1)
target_link_libraries(port_beken_chip_bus PRIVATE Threads::Threads)

xiaotai_host_test(port_beken_kv_ef
    SOURCES
        beken_kv_ef_test.c
        ../kv_ef.c
        ../../common/kv_worker.c
        ../../common/log_gate.c
        ../../common/log_store.c
        ../../host/os.c
        ../../host/mem.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common)
target_compile_definitions(port_beken_kv_ef PRIVATE XIAOTAI_BEKEN_HOST_TEST=1)
target_link_options(port_beken_kv_ef PRIVATE
    "LINKER:--wrap=xiaotai_mem_alloc"
    "LINKER:--wrap=xiaotai_mem_calloc"
    "LINKER:--wrap=xiaotai_task_create")
target_link_libraries(port_beken_kv_ef PRIVATE Threads::Threads)

xiaotai_host_test(port_beken_runtime
    SOURCES
        beken_runtime_test.c
        ../kv_ef.c
        ../mem.c
        ../sys.c
        ../log.c
        ../scratch.c
        ../console.c
        ../wifi.c
        ../../common/log_gate.c
        ../../common/console_text.c
        ../../host/os.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common)
target_compile_definitions(port_beken_runtime PRIVATE XIAOTAI_BEKEN_HOST_TEST=1)
target_link_libraries(port_beken_runtime PRIVATE Threads::Threads)
target_link_options(port_beken_runtime PRIVATE "LINKER:--wrap=xiaotai_delay_ms" "LINKER:--wrap=xiaotai_time_us")
if(TEST port_beken_runtime)
    foreach(case cold failed drain blocked reentrant)
        add_test(NAME port_beken_restart_${case} COMMAND port_beken_runtime ${case})
        set_tests_properties(port_beken_restart_${case} PROPERTIES LABELS beken TIMEOUT 10)
    endforeach()
endif()

xiaotai_host_test(port_beken_os
    SOURCES
        beken_os_test.c
        ../os.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common)
target_compile_definitions(port_beken_os PRIVATE XIAOTAI_BEKEN_HOST_TEST=1 configTICK_RATE_HZ=500U)

xiaotai_host_test(port_beken_console
    SOURCES
        beken_console_test.c
        ../console.c
        ../../common/console_text.c
        ../../host/os.c
        ../../host/mem.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common)
target_compile_definitions(port_beken_console PRIVATE XIAOTAI_BEKEN_HOST_TEST=1)
target_link_libraries(port_beken_console PRIVATE Threads::Threads)

if(UNIX)
    xiaotai_host_test(port_beken_net
        SOURCES
            beken_net_test.c
            ../tls_ca.c
            ../http.c
            ../mqtt.c
            ../mqtt_transport.c
            ../mqtt_packets.c
            ../clock.c
            ../../common/http_rules.c
            ../../common/mqtt_config.c
            ../../common/mqtt_stop.c
            ../../common/clock_gate.c
            ../../common/clock_ntp.c
            ../../host/os.c
            ../../host/mem.c
        INCLUDE_ONLY xiaotai_port
        INCLUDE mock_armino .. ../include ../../common)
    target_compile_definitions(port_beken_net PRIVATE
        XIAOTAI_BEKEN_HOST_TEST=1
        XIAOTAI_BK_MOCK_FCNTL=1
        XIAOTAI_BK_MOCK_SOCK_IO=1
        XIAOTAI_BK_DISABLE_DEFAULT_CA=1)
    target_link_options(port_beken_net PRIVATE
        "LINKER:--wrap=xiaotai_mem_alloc"
        "LINKER:--wrap=xiaotai_mem_calloc"
        "LINKER:--wrap=xiaotai_task_create")
    target_link_libraries(port_beken_net PRIVATE Threads::Threads)

    xiaotai_host_test(port_beken_default_ca
        SOURCES
            beken_default_ca_test.c
            ../chip_bk.c
            ../tls_ca.c
            ../http.c
            ../mqtt.c
            ../mqtt_transport.c
            ../mqtt_packets.c
            ../../common/http_rules.c
            ../../common/mqtt_config.c
            ../../common/mqtt_stop.c
            ../../host/os.c
            ../../host/mem.c
        INCLUDE_ONLY xiaotai_port
        INCLUDE mock_armino .. ../include ../../common)
    target_compile_definitions(port_beken_default_ca PRIVATE
        XIAOTAI_BEKEN_HOST_TEST=1
        XIAOTAI_BK_MOCK_FCNTL=1)
    target_link_libraries(port_beken_default_ca PRIVATE Threads::Threads)
endif()
