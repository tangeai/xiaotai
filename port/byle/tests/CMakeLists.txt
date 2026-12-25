# SPDX-License-Identifier: MIT
xiaotai_host_test(port_byle_time
    SOURCES time_test.c ../time.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. .)
target_compile_definitions(port_byle_time PRIVATE XIAOTAI_BYLE_TIME_SDK_HEADER="mock_time.h")

xiaotai_host_test(port_byle_sync
    SOURCES sync_test.c ../time.c ../sync.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. .)
target_compile_definitions(port_byle_sync PRIVATE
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

# Run the real shared worker against a simulated BR28 VM record.
xiaotai_host_test(port_byle_kv
    SOURCES kv_test.c ../kv_vm.c ../../common/kv_worker.c ../../common/log_gate.c
        ../../host/os.c ../../host/mem.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE . ../../common ../../host/include)
target_include_directories(port_byle_kv BEFORE PRIVATE ../include)
target_compile_definitions(port_byle_kv PRIVATE
    XIAOTAI_BYLE_KV_SDK_HEADER="mock_kv.h" XIAOTAI_BYLE_KV_VM_ID=1)
target_link_options(port_byle_kv PRIVATE
    "LINKER:--wrap=xiaotai_mem_alloc" "LINKER:--wrap=xiaotai_mem_free")
target_link_libraries(port_byle_kv PRIVATE Threads::Threads)
