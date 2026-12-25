# SPDX-License-Identifier: MIT
xiaotai_host_test(ui_theme_mono128 SOURCES mono128_test.c LINK xiaotai_theme_mono128 xiaotai_ui_core)

# Unsanitized stack-budget test: mono128 owner-timer render path with
# XIAOTAI_UI_TASK=0 and XIAOTAI_UI_OWNER_FRAME_WORKSPACE=1 must stay within
# XIAOTAI_FRAMEWORK_HANDLER_STACK_BYTES (3072 B).
set(_mono_stack_ui_core_srcs
    ${XIAOTAI_ROOT}/app/ui_core/src/key_gesture.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_core.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_store.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_registry.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_scene.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_input.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_task.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_power.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_frame.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_diag.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_inject.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_commands.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_touch.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_pointer.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_video.c
    ${XIAOTAI_ROOT}/app/ui_core/src/ui_no_lvgl.c
    ../src/mono_canvas.c
    ../src/mono_glyph5.c
    ../src/mono_pages.c
    ../src/mono_theme.c)

xiaotai_host_test(ui_theme_mono128_owner_stack
    SOURCES mono128_stack_test.c ${_mono_stack_ui_core_srcs}
    LINK xiaotai_port xiaotai_framework xiaotai_eventlog xiaotai_at m
    INCLUDE ../include ../src ${XIAOTAI_ROOT}/app/ui_core/include ${XIAOTAI_ROOT}/app/ui_core/src
    STACK)
target_compile_definitions(ui_theme_mono128_owner_stack PRIVATE
    CONFIG_XIAOTAI_UI_TASK=0
    CONFIG_XIAOTAI_UI_LVGL=0
    CONFIG_XIAOTAI_UI_OWNER_FRAME_WORKSPACE=1)
target_link_options(ui_theme_mono128_owner_stack PRIVATE
    LINKER:--wrap=xiaotai_time_us
    LINKER:--wrap=xiaotai_timer_start
    LINKER:--wrap=xiaotai_timer_cancel
    LINKER:--wrap=xiaotai_task_create)
