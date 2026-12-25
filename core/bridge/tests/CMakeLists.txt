# SPDX-License-Identifier: MIT
# The whole chain both ways over the in-process MQTT broker of the host port.
xiaotai_host_require(xiaotai_signaling xiaotai_contacts)
xiaotai_host_test(core_bridge SOURCES bridge_test.c LINK xiaotai_bridge xiaotai_signaling xiaotai_contacts)
if(TEST core_bridge)
    set_tests_properties(core_bridge PROPERTIES TIMEOUT 60)
endif()

xiaotai_host_test(desk_assembly SOURCES desk_assembly_test.c LINK xiaotai_desk_assembly xiaotai_framework xiaotai_port)
