# SPDX-License-Identifier: MIT
# The shared app stages the generated board table and this board's power hook.
if(ESP_PLATFORM)
    idf_build_get_property(project_dir PROJECT_DIR)
    idf_component_register(SRCS "${project_dir}/generated/xiaotai_board_gen.c" "${CMAKE_CURRENT_LIST_DIR}/board_hooks.c"
                           REQUIRES xiaotai_hal xiaotai_hal_drivers WHOLE_ARCHIVE)
endif()
