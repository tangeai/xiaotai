# SPDX-License-Identifier: MIT
xiaotai_host_test(net_rtc_stub SOURCES rtc_stub_test.c LINK xiaotai_rtc)
xiaotai_host_test(net_rtc_session SOURCES rtc_session_test.c LINK xiaotai_rtc)
xiaotai_host_test(net_rtc_loopback SOURCES rtc_loopback_test.c LINK xiaotai_rtc)
