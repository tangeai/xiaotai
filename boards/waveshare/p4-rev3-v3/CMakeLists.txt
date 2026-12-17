# SPDX-License-Identifier: MIT
# Board package of the Waveshare ESP32-P4 3.5" board: the board table (board.c) behind xiaotai/board_ops.h.
if(ESP_PLATFORM)
    idf_component_register(SRCS "${CMAKE_CURRENT_LIST_DIR}/board.c" REQUIRES xiaotai_hal xiaotai_hal_drivers xiaotai_hal_hosted xiaotai_hal_camera WHOLE_ARCHIVE)
endif()
