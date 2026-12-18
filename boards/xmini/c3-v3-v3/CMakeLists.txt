# SPDX-License-Identifier: MIT
# Board package of the Xmini-C3 V3 board: the board table (generated) behind xiaotai/board_ops.h.
if(ESP_PLATFORM)
    idf_build_get_property(project_dir PROJECT_DIR)
    idf_component_register(SRCS "${project_dir}/generated/xiaotai_board_gen.c"
                           REQUIRES xiaotai_hal xiaotai_hal_drivers WHOLE_ARCHIVE)
endif()
