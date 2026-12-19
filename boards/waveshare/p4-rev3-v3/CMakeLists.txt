# SPDX-License-Identifier: MIT
# Board package of the Waveshare ESP32-P4 3.5" board: the generated board table behind xiaotai/board_ops.h.
if(ESP_PLATFORM)
    idf_build_get_property(project_dir PROJECT_DIR)
    idf_component_register(SRCS "${project_dir}/generated/xiaotai_board_gen.c"
                           REQUIRES xiaotai_hal xiaotai_hal_drivers xiaotai_hal_hosted xiaotai_hal_camera WHOLE_ARCHIVE)
endif()
