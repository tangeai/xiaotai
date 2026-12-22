# SPDX-License-Identifier: MIT
xiaotai_host_test(core_media SOURCES media_test.c control_contract.c frame_contract.c LINK xiaotai_media)
xiaotai_host_test(core_media_pipeline SOURCES pipeline_test.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_encoder SOURCES encoder_test.c camera_fixture.c LINK xiaotai_media xiaotai_hal)
xiaotai_host_test(core_media_jpeg SOURCES jpeg_test.c camera_fixture.c LINK xiaotai_media xiaotai_hal)
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME core_media_unpaced COMMAND core_media_pipeline unpaced)
    set_tests_properties(core_media_unpaced PROPERTIES TIMEOUT 20 LABELS media)
endif()
