# SPDX-License-Identifier: MIT
xiaotai_host_test(signal_scan SOURCES signal_scan_test.c LINK xiaotai_signaling)
xiaotai_host_test(presence SOURCES presence_test.c LINK xiaotai_signaling)
target_link_options(presence PRIVATE -Wl,--wrap=xiaotai_mqtt_create)
