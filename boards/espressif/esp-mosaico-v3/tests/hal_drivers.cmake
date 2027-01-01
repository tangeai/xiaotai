# SPDX-License-Identifier: MIT
xiaotai_host_test(hal_power_gpio_idf SOURCES tests/power_gpio_idf_test.c ../adapters/power_gpio.c
                  "${CMAKE_CURRENT_LIST_DIR}/../board_hooks.c"
                  INCLUDE_ONLY xiaotai_port INCLUDE include ../assembly)
