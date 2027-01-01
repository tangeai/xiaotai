# SPDX-License-Identifier: MIT
# The backend source over the host fake of TiRTC, covering:
#   - default weak-symbol detection with and without the fake's jitter-buffer call,
#   - explicit XIAOTAI_TIRTC_HAS_JITTER=0 (both when the fake defines the symbol and when it does not),
#   - explicit XIAOTAI_TIRTC_HAS_JITTER=1 (strong symbol under -Wall -Wextra -Werror).
set(tirtc_sources ../src/rtc_tirtc.c
    ../src/rtc_tirtc_callbacks.c fake/fake_tirtc.c rtc_tirtc_test.c)
set(tirtc_include ${CMAKE_CURRENT_LIST_DIR}/../include ${CMAKE_CURRENT_LIST_DIR}/fake)
xiaotai_host_test(net_rtc_tirtc SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_link_options(net_rtc_tirtc PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(net_rtc_tirtc_no_jitter SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_compile_definitions(net_rtc_tirtc_no_jitter PRIVATE FAKE_TIRTC_NO_JITTER)
if(APPLE)
    # Allow just this weak import to be absent in the fake SDK.
    target_link_options(net_rtc_tirtc_no_jitter PRIVATE "LINKER:-U,_TiRtcEnableAudioJitterBuffer")
endif()
target_link_options(net_rtc_tirtc_no_jitter PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(net_rtc_tirtc_jitter_off SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_compile_definitions(net_rtc_tirtc_jitter_off PRIVATE XIAOTAI_TIRTC_HAS_JITTER=0)
target_link_options(net_rtc_tirtc_jitter_off PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(net_rtc_tirtc_jitter_off_absent SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_compile_definitions(net_rtc_tirtc_jitter_off_absent PRIVATE XIAOTAI_TIRTC_HAS_JITTER=0 FAKE_TIRTC_NO_JITTER)
target_link_options(net_rtc_tirtc_jitter_off_absent PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(net_rtc_tirtc_jitter_on SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_compile_definitions(net_rtc_tirtc_jitter_on PRIVATE XIAOTAI_TIRTC_HAS_JITTER=1)
target_link_options(net_rtc_tirtc_jitter_on PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")

# Fixed 16 kHz uplink/downlink pair, without duplex Opus or the SDK jitter symbol.
xiaotai_host_test(net_rtc_tirtc_fixed SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_compile_definitions(net_rtc_tirtc_fixed PRIVATE XIAOTAI_TIRTC_FIXED_AUDIO=1
                           XIAOTAI_TIRTC_HAS_JITTER=0 FAKE_TIRTC_NO_JITTER)
target_link_options(net_rtc_tirtc_fixed PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")

# Keep the default SDK tests unextended, as on existing devices.
xiaotai_host_test(net_rtc_tirtc_terminal SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
target_compile_definitions(net_rtc_tirtc_terminal PRIVATE XIAOTAI_RTC_EXTENDED_SDK=1)
target_link_options(net_rtc_tirtc_terminal PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")

xiaotai_host_require(xiaotai_media)
xiaotai_host_test(net_rtc_tirtc_playout_strong SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
xiaotai_host_test(net_rtc_tirtc_playout_weak SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
xiaotai_host_test(net_rtc_tirtc_playout_absent SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
xiaotai_host_test(net_rtc_tirtc_playout_omitted SOURCES ${tirtc_sources} LINK xiaotai_rtc INCLUDE ${tirtc_include})
foreach(mode IN ITEMS strong weak absent omitted)
    set(test net_rtc_tirtc_playout_${mode})
    target_link_libraries(${test} PRIVATE xiaotai_media)
    target_compile_definitions(${test} PRIVATE XIAOTAI_DEVICE_PLAYOUT=1)
    target_link_options(${test} PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
    if(mode STREQUAL "strong")
        target_compile_definitions(${test} PRIVATE XIAOTAI_TIRTC_HAS_JITTER=1)
    elseif(mode STREQUAL "omitted")
        target_compile_definitions(${test} PRIVATE XIAOTAI_TIRTC_HAS_JITTER=0 FAKE_TIRTC_NO_JITTER)
    elseif(mode STREQUAL "absent")
        target_compile_definitions(${test} PRIVATE FAKE_TIRTC_NO_JITTER)
        if(APPLE)
            target_link_options(${test} PRIVATE "LINKER:-U,_TiRtcEnableAudioJitterBuffer")
        endif()
    endif()
endforeach()

xiaotai_host_test(net_rtc_tirtc_playout_replay
    SOURCES ../src/rtc_tirtc.c
    ../src/rtc_tirtc_callbacks.c fake/fake_tirtc.c playout_replay.c
            "${XIAOTAI_ROOT}/core/media/tests/device_playout_test.c"
    INCLUDE ${tirtc_include} LINK xiaotai_rtc test_device_media)
target_compile_definitions(net_rtc_tirtc_playout_replay PRIVATE XT_TRANSPORT_REPLAY=1)
target_link_options(net_rtc_tirtc_playout_replay PRIVATE "LINKER:--wrap=xiaotai_mem_alloc"
    "LINKER:--wrap=xiaotai_event_emit" "LINKER:--wrap=xt_jitter_snapshot"
    "LINKER:--wrap=xiaotai_media_split_pcma_downlink")
