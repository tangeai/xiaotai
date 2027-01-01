# SPDX-License-Identifier: MIT
xiaotai_host_test(net_rtc_stub SOURCES rtc_stub_test.c LINK xiaotai_rtc)
xiaotai_host_test(net_rtc_session SOURCES rtc_session_test.c LINK xiaotai_rtc)
xiaotai_host_test(net_rtc_loopback SOURCES rtc_loopback_test.c LINK xiaotai_rtc)

# Exercise startup rollback against the adapter with two callbacks in flight.
xiaotai_host_test(net_rtc_start_pins
    SOURCES rtc_start_pins_test.c ../tirtc/src/rtc_tirtc.c
    ../tirtc/src/rtc_tirtc_callbacks.c ../tirtc/tests/fake/fake_tirtc.c
    INCLUDE ../tirtc/include ../tirtc/tests/fake LINK xiaotai_rtc pthread TIMEOUT 10)
target_compile_definitions(net_rtc_start_pins PRIVATE XIAOTAI_RTC_START_INTERLEAVING_TEST=1 FAKE_TIRTC_LISTEN_ONLY)
target_link_options(net_rtc_start_pins PRIVATE LINKER:--wrap=xiaotai_signal_take)
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME net_rtc_start_pins_timeout COMMAND net_rtc_start_pins timeout)
    set_tests_properties(net_rtc_start_pins_timeout PROPERTIES LABELS rtc TIMEOUT 10)
endif()
if(XIAOTAI_HOST_SANITIZE AND TARGET cloud_service)
    add_test(NAME net_rtc_start_quarantine COMMAND cloud_service extension quarantine)
    set_tests_properties(net_rtc_start_quarantine PROPERTIES LABELS rtc TIMEOUT 10)
endif()

xiaotai_host_test(net_rtc_whip_diagnostics
    SOURCES whip_diagnostics_test.c ../tirtc/src/rtc_tirtc.c
    ../tirtc/src/rtc_tirtc_callbacks.c ../tirtc/tests/fake/fake_tirtc.c
    INCLUDE ../tirtc/include ../tirtc/tests/fake LINK xiaotai_rtc)
target_compile_definitions(net_rtc_whip_diagnostics PRIVATE FAKE_TIRTC_LISTEN_ONLY)
