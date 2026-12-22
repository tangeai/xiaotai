# SPDX-License-Identifier: MIT
# The query layer over a stub board: once with a board whose bring-up
# succeeds, once with one whose bring-up fails.
xiaotai_host_test(hal_queries SOURCES hal_test.c video_encoder_contract.c LINK xiaotai_hal)
xiaotai_host_test(hal_init_failure SOURCES hal_test.c LINK xiaotai_hal)
target_compile_definitions(hal_init_failure PRIVATE HAL_TEST_FAIL=1)
