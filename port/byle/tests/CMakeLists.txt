# SPDX-License-Identifier: MIT
xiaotai_host_test(port_byle_time
    SOURCES time_test.c ../time.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. . ../../common)
target_compile_definitions(port_byle_time PRIVATE XIAOTAI_BYLE_TIME_SDK_HEADER="mock_time.h")

xiaotai_host_test(port_byle_sta
    SOURCES sta_test.c ../sta.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE ..)

xiaotai_host_test(port_byle_uart_tx
    SOURCES uart_tx_test.c ../uart_tx.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE . .. ../include)
target_compile_definitions(port_byle_uart_tx PRIVATE XIAOTAI_BYLE_TX_SDK_HEADER="mock_tx.h")

xiaotai_host_test(port_byle_ble_rx
    SOURCES ble_rx_test.c ../ble_rx.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. ../include)

xiaotai_host_test(port_byle_ble_gatt
    SOURCES ble_gatt_test.c ../ble_gatt.c ../ble_rx.c ../gpio.c ../../tests/chip_suite.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE . .. ../include ../../common ../../tests)
target_compile_definitions(port_byle_ble_gatt PRIVATE XIAOTAI_BYLE_BLE_PROVISION=1
    XIAOTAI_BYLE_GPIO_SDK_HEADER="mock_gpio.h" XIAOTAI_BYLE_GATT_SDK_HEADER="mock_gatt.h")

# Faults latch until restart. Use separate processes with the same production objects.
add_test(NAME port_byle_ble_gatt_publish COMMAND port_byle_ble_gatt publish)
add_test(NAME port_byle_ble_gatt_install_fault COMMAND port_byle_ble_gatt install-fault)
add_test(NAME port_byle_ble_gatt_close COMMAND port_byle_ble_gatt close)
add_test(NAME port_byle_ble_gatt_fault COMMAND port_byle_ble_gatt fault)
add_test(NAME port_byle_ble_gatt_forever COMMAND port_byle_ble_gatt forever)
set_tests_properties(port_byle_ble_gatt_publish port_byle_ble_gatt_install_fault
    port_byle_ble_gatt_close port_byle_ble_gatt_fault port_byle_ble_gatt_forever
    PROPERTIES LABELS byle TIMEOUT 10)

xiaotai_host_test(port_byle_clock_dns
    SOURCES clock_dns_test.c ../clock_dns.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. . ../../common)
target_compile_definitions(port_byle_clock_dns PRIVATE XIAOTAI_BYLE_DNS_SDK_HEADER="mock_clock_dns.h")

xiaotai_host_test(port_byle_sync
    SOURCES sync_test.c ../time.c ../sync.c ../timezone.c ../../common/clock_gate.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. . ../../common)
# Source properties are local to this test directory. Keep libc intact for all other users.
set_property(SOURCE ../../common/clock_gate.c APPEND PROPERTY COMPILE_DEFINITIONS
    setenv=byle_zone_setenv tzset=byle_zone_apply localtime_r=byle_zone_localtime_r)
target_compile_definitions(port_byle_sync PRIVATE XIAOTAI_CLOCK_TEST_CONTROLS=1
    XIAOTAI_BYLE_TIME_SDK_HEADER="mock_time.h"
    XIAOTAI_BYLE_SYNC_SDK_HEADER="mock_sync.h")

xiaotai_host_test(port_byle_mem
    SOURCES mem_test.c ../mem.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. .)
target_compile_definitions(port_byle_mem PRIVATE XIAOTAI_BYLE_MEM_SDK_HEADER="mock_mem.h")

xiaotai_host_test(port_byle_task
    SOURCES task_test.c ../task.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. .)
target_compile_definitions(port_byle_task PRIVATE XIAOTAI_BYLE_TASK_SDK_HEADER="mock_task.h")

xiaotai_host_test(port_byle_log
    SOURCES log_test.c mock_log.c ../log.c ../../common/log_gate.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE . ../../common)
target_include_directories(port_byle_log BEFORE PRIVATE ../include)
target_compile_definitions(port_byle_log PRIVATE XIAOTAI_BYLE_LOG_SDK_HEADER="mock_log.h")
target_link_options(port_byle_log PRIVATE "LINKER:--wrap=puts")
target_link_libraries(port_byle_log PRIVATE Threads::Threads)

# Exercise both the unconfigured default and a simulated user VM item.
foreach(target IN ITEMS port_byle_kv port_byle_kv_unassigned)
    xiaotai_host_test(${target}
        SOURCES kv_test.c ../kv_vm.c mock_log.c ../log.c ../../common/kv_worker.c ../../common/log_gate.c
            ../../host/os.c ../../host/mem.c
        INCLUDE_ONLY xiaotai_port
        INCLUDE . ../../common ../../host/include)
    target_include_directories(${target} BEFORE PRIVATE ../include)
    target_compile_definitions(${target} PRIVATE XIAOTAI_BYLE_LOG_SDK_HEADER="mock_log.h"
        XIAOTAI_BYLE_KV_SDK_HEADER="mock_kv.h")
    target_link_options(${target} PRIVATE "LINKER:--wrap=xiaotai_require_internal_stack"
        "LINKER:--wrap=xiaotai_mem_alloc" "LINKER:--wrap=xiaotai_mem_free")
    target_link_libraries(${target} PRIVATE Threads::Threads)
endforeach()
target_compile_definitions(port_byle_kv PRIVATE XIAOTAI_BYLE_KV_VM_ID=1)

xiaotai_host_test(port_byle_gpio
    SOURCES gpio_test.c ../gpio.c ../../tests/chip_suite.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE . ../include ../../common ../../tests)
target_compile_definitions(port_byle_gpio PRIVATE XIAOTAI_BYLE_GPIO_SDK_HEADER="mock_gpio.h")

xiaotai_host_test(port_byle_pcm
    SOURCES pcm_test.c ../pcm.c ../gpio.c ../../tests/chip_suite.c
    LINK xiaotai_port
    INCLUDE . .. ../include ../../common ../../tests)
target_compile_definitions(port_byle_pcm PRIVATE XIAOTAI_BYLE_PCM=1
    XIAOTAI_BYLE_GPIO_SDK_HEADER="mock_gpio.h" XIAOTAI_BYLE_PCM_SDK_HEADER="mock_pcm.h")
target_link_options(port_byle_pcm PRIVATE
    "LINKER:--wrap=xiaotai_signal_take" "LINKER:--wrap=xiaotai_time_us"
    "LINKER:--wrap=xiaotai_task_create" "LINKER:--wrap=xiaotai_task_wait_notify"
    "LINKER:--wrap=xiaotai_delay_ms" "LINKER:--wrap=xiaotai_in_isr"
    "LINKER:--wrap=xiaotai_critical_init" "LINKER:--wrap=xiaotai_critical_enter"
    "LINKER:--wrap=xiaotai_signal_deinit"
    "LINKER:--wrap=xiaotai_critical_exit" "LINKER:--wrap=xiaotai_signal_give_from_isr")
