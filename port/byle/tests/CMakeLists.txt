# SPDX-License-Identifier: MIT
xiaotai_host_test(port_byle_time
    SOURCES time_test.c ../time.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE .. .)
target_compile_definitions(port_byle_time PRIVATE XIAOTAI_BYLE_TIME_SDK_HEADER="mock_time.h")
