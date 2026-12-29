# SPDX-License-Identifier: MIT
xiaotai_host_test(core_call SOURCES call_test.c LINK xiaotai_call xiaotai_signaling)
target_link_options(core_call PRIVATE LINKER:--wrap=xiaotai_timer_start)

xiaotai_host_test(core_cloud_link_wake SOURCES cloud_link_wake_test.c cloud_stub.c
    INCLUDE ../src LINK xiaotai_call xiaotai_identity TIMEOUT 15)
target_link_options(core_cloud_link_wake PRIVATE LINKER:--wrap=xiaotai_delay_ms
    LINKER:--wrap=xiaotai_signal_take LINKER:--wrap=xiaotai_event_emit LINKER:--wrap=xiaotai_critical_init
    LINKER:--wrap=xiaotai_mutex_init)
