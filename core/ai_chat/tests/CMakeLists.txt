# SPDX-License-Identifier: MIT
xiaotai_host_test(core_ai_chat SOURCES ai_chat_test.c LINK xiaotai_ai_chat xiaotai_call)
xiaotai_host_test(core_ai_wire SOURCES ai_wire_test.c LINK xiaotai_api)

# Reproduce a complete interruption / early audio / end sequence through
# the wire encoder and the transport's packet staging logic.
xiaotai_host_test(core_ai_turn
    SOURCES "${XIAOTAI_ROOT}/tests/host/terminal/turn_test.c"
    INCLUDE "${XIAOTAI_ROOT}/net/api/src"
    INCLUDE_ONLY xiaotai_media xiaotai_rtc
    LINK xiaotai_api)
target_compile_definitions(core_ai_turn PRIVATE XIAOTAI_LIVE_PACKET_AUDIO=1)
