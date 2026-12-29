# SPDX-License-Identifier: MIT
# Host companion provider and standalone replays use the same private renderer.
add_library(xiaotai_theme_dual_eye STATIC dual_eye.c)
target_link_libraries(xiaotai_theme_dual_eye PRIVATE xiaotai_ui_core lvgl::lvgl)
