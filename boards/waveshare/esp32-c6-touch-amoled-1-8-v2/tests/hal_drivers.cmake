# SPDX-License-Identifier: MIT
xiaotai_host_test(hal_tca9554_amoled_hooks SOURCES tests/waveshare_c6_amoled_hooks_test.c
                  "${CMAKE_CURRENT_LIST_DIR}/../board_hooks.c"
                  INCLUDE_ONLY xiaotai_hal xiaotai_port INCLUDE include)
