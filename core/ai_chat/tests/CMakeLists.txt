# SPDX-License-Identifier: MIT
xiaotai_host_test(core_ai_chat SOURCES ai_chat_test.c LINK xiaotai_ai_chat xiaotai_call)
xiaotai_host_test(core_ai_wire SOURCES ai_wire_test.c LINK xiaotai_ai_chat xiaotai_json)
