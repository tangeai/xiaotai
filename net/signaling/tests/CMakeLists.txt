# SPDX-License-Identifier: MIT
xiaotai_host_test(signal_scan SOURCES signal_scan_test.c LINK xiaotai_signaling)
xiaotai_host_test(presence SOURCES presence_test.c LINK xiaotai_signaling)
