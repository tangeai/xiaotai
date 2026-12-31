# SPDX-License-Identifier: MIT
# Host tests of the event-scheduling framework (depends only on the port).
# framework_core is in core/identity/tests: its fixture boots the identity engine (L2) as the setting store.
if(XIAOTAI_HOST_SANITIZE)
    foreach(std IN ITEMS c11 c++17 c++20)
        if(std STREQUAL "c11")
            set(compiler ${CMAKE_C_COMPILER} -x c)
        else()
            set(compiler ${CMAKE_CXX_COMPILER} -x c++)
        endif()
        string(REPLACE "++" "pp" suffix "${std}")
        add_test(NAME framework_net_fault_contract_${suffix}
            COMMAND ${compiler} -std=${std} -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
                "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
                "-I${XIAOTAI_ROOT}/port/host/include" "-I${XIAOTAI_ROOT}/hal/include" "-I${XIAOTAI_ROOT}/net/include"
                "${CMAKE_CURRENT_SOURCE_DIR}/net_fault_contract_test.c")
        set_tests_properties(framework_net_fault_contract_${suffix} PROPERTIES LABELS xiaotai_framework TIMEOUT 30)
        add_test(NAME framework_event_abi_${suffix}
            COMMAND ${compiler} -std=${std} -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
                "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
                "-I${XIAOTAI_ROOT}/port/host/include"
                "-I${XIAOTAI_ROOT}/hal/include" "-I${XIAOTAI_ROOT}/net/include"
                "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/core/media/include"
                "${CMAKE_CURRENT_SOURCE_DIR}/event_abi_contract.c")
        set_tests_properties(framework_event_abi_${suffix} PROPERTIES LABELS xiaotai_framework TIMEOUT 30)
        add_test(NAME framework_product_policy_${suffix}
            COMMAND ${compiler} -std=${std} -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
                "-I${XIAOTAI_ROOT}/common/framework/include"
                "${CMAKE_CURRENT_SOURCE_DIR}/product_policy_contract_test.c")
        set_tests_properties(framework_product_policy_${suffix} PROPERTIES LABELS xiaotai_framework TIMEOUT 30)
    endforeach()

    set(framework_call_modes_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/call_modes_contract_test.c")
    add_test(NAME framework_call_modes_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${framework_call_modes_contract_flags})
    add_test(NAME framework_call_modes_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${framework_call_modes_contract_flags})
    add_test(NAME framework_call_modes_contract_cpp20
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -x c++ ${framework_call_modes_contract_flags})
    set_tests_properties(framework_call_modes_contract_c11 framework_call_modes_contract_cpp17
                         framework_call_modes_contract_cpp20 PROPERTIES LABELS "xiaotai_framework" TIMEOUT 30)

    set(live_assembly_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "-I${XIAOTAI_ROOT}/port/host/include"
        "-I${XIAOTAI_ROOT}/app/status_panel/include"
        "-I${XIAOTAI_ROOT}/app/desk_console/include"
        "-I${XIAOTAI_ROOT}/core/desk/include"
        "-I${XIAOTAI_ROOT}/core/media/include"
        "-I${XIAOTAI_ROOT}/net/include"
        "-I${XIAOTAI_ROOT}/net/api/include"
        "-I${XIAOTAI_ROOT}/hal/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/live_assembly_contract_test.c")
    add_test(NAME framework_live_assembly_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${live_assembly_contract_flags})
    add_test(NAME framework_live_assembly_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${live_assembly_contract_flags})
    set_tests_properties(framework_live_assembly_contract_c11 framework_live_assembly_contract_cpp17
                         PROPERTIES LABELS "xiaotai_framework" TIMEOUT 30)
    # Compile ui_surface.h with ONLY common/framework/include (no port/, hal/, net/ or SDK paths).
    set(ui_surface_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/common/framework/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/ui_surface_contract_test.c")
    add_test(NAME framework_ui_surface_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${ui_surface_contract_flags})
    add_test(NAME framework_ui_surface_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${ui_surface_contract_flags})
    set_tests_properties(framework_ui_surface_contract_c11 framework_ui_surface_contract_cpp17
                         PROPERTIES LABELS "xiaotai_framework" TIMEOUT 30)
endif()
xiaotai_host_test(framework_net_fault SOURCES net_fault_contract_test.c INCLUDE_ONLY xiaotai_framework
                  INCLUDE "${XIAOTAI_ROOT}/hal/include" "${XIAOTAI_ROOT}/net/include")
xiaotai_host_test(framework_product_policy SOURCES product_policy_contract_test.c INCLUDE ../include)
xiaotai_host_test(framework_stack_measure STACK SOURCES stack_measure_test.c LINK xiaotai_framework)
xiaotai_host_test(framework_command_completion SOURCES command_completion_test.c LINK xiaotai_framework)
target_link_options(framework_command_completion PRIVATE "LINKER:--wrap=xiaotai_signal_give")
xiaotai_host_test(framework_command_publication SOURCES command_publication_test.c LINK xiaotai_framework TIMEOUT 30)
xiaotai_host_test(framework_restart_zero_clock SOURCES restart_zero_clock_test.c LINK xiaotai_framework TIMEOUT 30)
target_link_options(framework_restart_zero_clock PRIVATE "LINKER:--wrap=xiaotai_time_us")
xiaotai_host_test(framework_task_scope SOURCES task_scope_test.c LINK xiaotai_framework TIMEOUT 30)
target_link_options(framework_task_scope PRIVATE
    "LINKER:--wrap=xiaotai_signal_give" "LINKER:--wrap=xiaotai_signal_take"
    "LINKER:--wrap=xiaotai_delay_ms" "LINKER:--wrap=xiaotai_mem_calloc"
    "LINKER:--wrap=xiaotai_mem_free"
    "LINKER:--wrap=xiaotai_signal_init" "LINKER:--wrap=xiaotai_signal_deinit"
    "LINKER:--wrap=xiaotai_task_create")
xiaotai_host_test(framework_subscription_lifecycle SOURCES subscription_lifecycle_test.c
                  LINK xiaotai_framework INCLUDE ../src)
target_link_options(framework_subscription_lifecycle PRIVATE "LINKER:--wrap=xiaotai_mem_calloc"
                    "LINKER:--wrap=xiaotai_mem_alloc")
add_test(NAME framework_subscription_publication COMMAND framework_subscription_lifecycle --publication)
set_tests_properties(framework_subscription_publication PROPERTIES LABELS "xiaotai_framework" TIMEOUT 30)
xiaotai_host_test(framework_settings_storage SOURCES settings_storage_test.c LINK xiaotai_framework INCLUDE ../internal)
add_test(NAME framework_settings_confirmation_fallback COMMAND framework_settings_storage fallback)
set_tests_properties(framework_settings_confirmation_fallback PROPERTIES LABELS xiaotai_framework TIMEOUT 10)
xiaotai_host_test(framework_caller_owner SOURCES caller_owner_test.c LINK xiaotai_framework)
xiaotai_host_test(framework_owner_publication SOURCES owner_publication_test.c LINK xiaotai_framework)
target_link_options(framework_owner_publication PRIVATE "LINKER:--wrap=xiaotai_task_create"
    "LINKER:--wrap=xiaotai_task_wait_notify" "LINKER:--wrap=xiaotai_signal_init"
    "LINKER:--wrap=xiaotai_signal_deinit" "LINKER:--wrap=xiaotai_signal_take")
xiaotai_host_test(framework_tagged_queue SOURCES queue_tagged_test.c INCLUDE ../src LINK xiaotai_framework)
target_link_options(framework_tagged_queue PRIVATE "LINKER:--wrap=xiaotai_queue_init"
    "LINKER:--wrap=xiaotai_queue_send" "LINKER:--wrap=xiaotai_delay_ms")
xiaotai_host_test(framework_terminal_reserve SOURCES terminal_reserve_test.c LINK xiaotai_framework)
target_link_options(framework_terminal_reserve PRIVATE "LINKER:--wrap=xiaotai_queue_send")
xiaotai_host_test(framework_resource_lease SOURCES resource_lease_test.c LINK xiaotai_framework)
target_link_options(framework_resource_lease PRIVATE "LINKER:--wrap=xiaotai_time_us")

xiaotai_host_test(framework_live_options_c11 SOURCES live_options_test.c INCLUDE_ONLY xiaotai_framework
                  INCLUDE "${XIAOTAI_ROOT}/assembly" "${XIAOTAI_ROOT}/app/status_panel/include")
xiaotai_host_test(framework_live_options_cpp20 SOURCES live_options_test.cpp INCLUDE_ONLY xiaotai_framework
                  INCLUDE "${XIAOTAI_ROOT}/assembly" "${XIAOTAI_ROOT}/app/status_panel/include")
xiaotai_host_test(framework_event_catalog SOURCES event_catalog_test.c INCLUDE_ONLY xiaotai_framework)
