# SPDX-License-Identifier: MIT
# The build entry verifies both downloaded and cached sources before make.
set(lvgl_root "$ENV{XT_LVGL_DIR}")
if(NOT lvgl_root OR NOT EXISTS "${lvgl_root}/lvgl.h")
    message(FATAL_ERROR "Run tools/build.sh to prepare the verified LVGL sources")
endif()
file(GLOB_RECURSE lvgl_sources "${lvgl_root}/src/*.c")
armino_component_register(SRCS ${lvgl_sources} INCLUDE_DIRS "${lvgl_root}")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(CONFIG_LVGL)
        message(FATAL_ERROR "Disable the SDK LVGL component before linking xiaotai_lvgl9")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        LV_KCONFIG_IGNORE=1 LV_CONF_PATH="${CMAKE_CURRENT_LIST_DIR}/lv_conf.h")
    target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu11)
endif()
