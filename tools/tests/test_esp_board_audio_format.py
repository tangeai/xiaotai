"""Board audio formats and lifecycle must remain platform neutral."""

from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware.board_registry import find_board, load_boards  # noqa: E402


BOARDS = load_boards(ROOT)
BK7258_PROJECT = find_board(BOARDS, "lckfb-bk7258").project_path(ROOT)
SZPI_PROJECT = find_board(BOARDS, "lckfb-esp32s3").project_path(ROOT)
P4_PROJECTS = tuple(
    find_board(BOARDS, board_id).project_path(ROOT)
    for board_id in (
        "waveshare-esp32p4-touch-lcd-43c-v10",
    )
)


class BoardAudioFormatTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cmake"), "requires CMake")
    def test_pcm_private_dependencies_without_codec(self) -> None:
        # IDF discovers component requirements before sdkconfig is available.
        # Do not let an unrelated display or codec supply the I2S edge.
        with tempfile.TemporaryDirectory() as work:
            script = Path(work) / "pcm.cmake"
            script.write_text(r"""
cmake_minimum_required(VERSION 3.22)
include("${root}/firmware/esp-idf/xiaotai_components.cmake")
xiaotai_components(xiaotai_port)
set(ESP_PLATFORM ON)
set(CMAKE_BUILD_EARLY_EXPANSION ON)
macro(idf_component_register)
    cmake_parse_arguments(req "" "" "SRCS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    set(${COMPONENT_NAME}_private ${req_PRIV_REQUIRES})
    set(${COMPONENT_NAME}_public ${req_REQUIRES})
    return()
endmacro()
foreach(dir IN LISTS XIAOTAI_COMPONENT_DIRS)
    get_filename_component(COMPONENT_NAME "${dir}" NAME)
    if(COMPONENT_NAME MATCHES "^xiaotai_(port|pcm_backend)$")
        include("${dir}/CMakeLists.txt")
    endif()
endforeach()
if(NOT "xiaotai_pcm_backend" IN_LIST xiaotai_port_private OR
   NOT "esp_driver_i2s" IN_LIST xiaotai_pcm_backend_private OR
   "espressif__esp_codec_dev" IN_LIST xiaotai_pcm_backend_private OR
   "esp_driver_i2s" IN_LIST xiaotai_port_private OR
   "esp_driver_i2s" IN_LIST xiaotai_pcm_backend_public OR
   "esp_driver_i2s" IN_LIST xiaotai_port_public)
    message(FATAL_ERROR "PCM needs a private I2S dependency independent of the optional codec")
endif()
""", encoding="utf-8")
            subprocess.run(["cmake", f"-Droot={ROOT}", "-P", script], cwd=work, check=True)

    def test_format_contract_is_platform_neutral(self) -> None:
        contract = (
            ROOT / "platforms/common/include/xiaotai_board_audio.h"
        ).read_text()
        self.assertIn("XIAOTAI_CAPTURE_MONO_MIC", contract)
        self.assertIn("xiaotai_board_audio_format_is_valid", contract)
        self.assertIn("int (*request_stop)(void *context);", contract)
        self.assertIn("int (*stop)(void *context);", contract)
        self.assertFalse(
            (ROOT / "platforms/esp-idf/include/xiaotai_board_audio.h").exists()
        )

    def test_szpi_microphone_reference_layout(self) -> None:
        board = (ROOT / "boards/lckfb/esp32s3/board_adapter.c").read_text()
        media = (SZPI_PROJECT / "components/starter_media/src/starter_media.c").read_text()
        self.assertIn(".capture_layout = XIAOTAI_CAPTURE_MIC_PLAYBACK_REFERENCE", board)
        self.assertIn("szpi_board_audio_adapter()", media)
        self.assertIn("s_audio_adapter->format", media)
        self.assertIn("XIAOTAI_CAPTURE_MIC_PLAYBACK_REFERENCE", media)

    def test_waveshare_p4_projects_use_common_audio_operations(self) -> None:
        board = find_board(BOARDS, "waveshare-esp32p4-touch-lcd-43c-v10")
        self.assertEqual(board.data["schema_version"], 2)
        self.assertEqual(board.project_dir, "firmware/esp-idf/app")
        adc = board.data["wiring"]["devices"]["adc"]
        audio = board.data["wiring"]["devices"]["audio"]
        self.assertEqual(adc["driver"], "es7210")
        self.assertEqual((adc["tdm_slots"], adc["mic_slot"], adc["reference_slot"]), (4, 2, 1))
        self.assertEqual(audio["driver"], "es8311")
        driver = (ROOT / "hal/drivers/esp-idf/audio_es8311.c").read_text()
        self.assertIn("xiaotai_audio_es8311_create", driver)
        self.assertIn(".reference_mask = reference_slot(a)", driver)

    def test_s3_camera_contract_hides_esp_camera_frame_type(self) -> None:
        contract = (
            ROOT / "platforms/common/include/xiaotai_board_camera.h"
        ).read_text()
        self.assertIn("xiaotai_board_camera_adapter_t", contract)
        self.assertIn("void *token", contract)
        for header_path, media_path, accessor in (
            (
                "boards/lckfb/esp32s3/board_adapter.h",
                str(
                    SZPI_PROJECT.relative_to(ROOT)
                    / "components/starter_media/src/starter_media.c"
                ),
                "szpi_board_camera_adapter()",
            ),
        ):
            header = (ROOT / header_path).read_text()
            media = (ROOT / media_path).read_text()
            self.assertNotIn("camera_fb_t", header)
            self.assertIn(accessor, media)
            self.assertIn("s_camera_adapter->acquire", media)
            self.assertIn("s_camera_adapter->release", media)


if __name__ == "__main__":
    unittest.main()
