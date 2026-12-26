# SPDX-License-Identifier: MIT
xiaotai_host_test(core_media SOURCES media_test.c control_contract.c frame_contract.c LINK xiaotai_media)
xiaotai_host_test(core_media_pipeline SOURCES pipeline_test.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_encoder SOURCES encoder_test.c camera_fixture.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_jpeg SOURCES jpeg_test.c camera_fixture.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_native_h264 SOURCES native_h264_test.c LINK xiaotai_media xiaotai_hal xiaotai_framework)
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME core_media_unpaced COMMAND core_media_pipeline unpaced)
    set_tests_properties(core_media_unpaced PROPERTIES TIMEOUT 20 LABELS media)
endif()

# Exercise the production pipeline and HAL with host device implementations.
xiaotai_host_test(core_media_wire SOURCES wire_test.c camera_fixture.c
                  ../../../hal/src/video_encoder.c LINK xiaotai_media xiaotai_hal)
xiaotai_enable_video_camera(core_media_wire)
xiaotai_host_test(core_media_h264_downscale SOURCES h264_downscale_test.c
                  ../../../hal/src/video_encoder.c LINK xiaotai_media xiaotai_hal)
xiaotai_enable_video_camera(core_media_h264_downscale)
target_link_options(core_media_h264_downscale PRIVATE "LINKER:--wrap=xiaotai_mem_alloc")
xiaotai_host_test(core_media_video_decoder SOURCES video_decoder_pipeline_test.c
                  ../src/video.c ../../../hal/src/video_decoder.c
                  LINK xiaotai_media xiaotai_hal xiaotai_framework INCLUDE ../src ../../../port/esp-idf)
target_compile_definitions(core_media_video_decoder PRIVATE
                           XIAOTAI_MEDIA_REQUIRE_HAL=1 XIAOTAI_MEDIA_VIDEO_TEST=1 XIAOTAI_VIDEO_DECODER=1)
xiaotai_host_test(core_media_camera_stack SOURCES camera_stack_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_camera_stack PRIVATE "LINKER:--wrap=xiaotai_task_create"
                    "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(core_media_diagnostics SOURCES diagnostics_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_diagnostics PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(core_media_playback_queue SOURCES playback_queue_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_playback_queue PRIVATE "LINKER:--wrap=xiaotai_mem_has_external"
                    "LINKER:--wrap=xiaotai_media_bridge_close"
                    "LINKER:--wrap=xiaotai_mem_alloc")
xiaotai_host_test(core_media_playback_rollback SOURCES playback_rollback_test.c LINK xiaotai_media xiaotai_hal xiaotai_framework)
xiaotai_host_test(core_media_loopback SOURCES loopback_test.c LINK xiaotai_media xiaotai_hal)
target_link_options(core_media_loopback PRIVATE "LINKER:--wrap=xiaotai_mem_alloc" "LINKER:--wrap=xiaotai_mem_free")
xiaotai_host_test(core_media_aec SOURCES aec_test.c LINK xiaotai_media xiaotai_hal)
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME core_media_aec_bypass COMMAND core_media_aec bypass)
    add_test(NAME core_media_aec_unavailable COMMAND core_media_aec unavailable)
    add_test(NAME core_media_aec_duplex COMMAND core_media_aec duplex)
    set_tests_properties(core_media_aec_bypass core_media_aec_unavailable core_media_aec_duplex
                         PROPERTIES TIMEOUT 20 LABELS media)
endif()
