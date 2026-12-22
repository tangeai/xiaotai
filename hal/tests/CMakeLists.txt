# SPDX-License-Identifier: MIT
# The query layer over a stub board: once with a board whose bring-up
# succeeds, once with one whose bring-up fails.
xiaotai_host_test(hal_queries SOURCES hal_test.c audio_aec_contract.c video_encoder_contract.c LINK xiaotai_hal)
xiaotai_host_test(hal_init_failure SOURCES hal_test.c LINK xiaotai_hal)
target_compile_definitions(hal_init_failure PRIVATE HAL_TEST_FAIL=1)

xiaotai_host_test(hal_video_encoder SOURCES video_encoder_test.c
                  ../src/video_encoder.c LINK xiaotai_hal)
xiaotai_enable_video_camera(hal_video_encoder)
