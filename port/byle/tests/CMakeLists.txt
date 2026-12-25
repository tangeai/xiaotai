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
