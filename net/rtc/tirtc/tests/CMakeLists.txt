# SPDX-License-Identifier: MIT
# The backend source over the host fake of TiRTC, once with the fake's
# jitter-buffer call and once without it (as the official 2.6.3 package).
set(tirtc_sources ../src/rtc_tirtc.c fake/fake_tirtc.c rtc_tirtc_test.c)
set(tirtc_include ${CMAKE_CURRENT_LIST_DIR}/../include ${CMAKE_CURRENT_LIST_DIR}/fake)
xiaotai_host_test(net_rtc_tirtc SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
xiaotai_host_test(net_rtc_tirtc_no_jitter SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_compile_definitions(net_rtc_tirtc_no_jitter PRIVATE FAKE_TIRTC_NO_JITTER)
