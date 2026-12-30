# SPDX-License-Identifier: MIT
"""Configure the real port target without an IDF installation."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PROJECT = r"""
cmake_minimum_required(VERSION 3.22)
project(port_caps C)
set(ESP_PLATFORM ON)
set(COMPONENT_LIB port_archive)
function(idf_build_get_property)
endfunction()
function(idf_component_get_property)
endfunction()
function(idf_component_register)
    cmake_parse_arguments(req "" "" "PRIV_REQUIRES" ${ARGN})
    add_library(port_archive STATIC "${REPO}/port/common/chip.c")
    set_property(TARGET port_archive PROPERTY PRIVATE_DEPS "${req_PRIV_REQUIRES}")
endfunction()
add_subdirectory("${REPO}/port" port)
foreach(prop PRIVATE_DEPS SOURCES COMPILE_DEFINITIONS)
    get_target_property(value port_archive ${prop})
    file(WRITE "${CMAKE_BINARY_DIR}/${prop}" "${value}")
endforeach()
"""


@unittest.skipUnless(shutil.which("cmake"), "requires CMake")
class EspPortCapabilities(unittest.TestCase):
    def test_port_capabilities(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "CMakeLists.txt").write_text(PROJECT, encoding="ascii")
            for chip, psram, native, remote, cache, wifi in (
                ("esp32s31", 1, 1, 0, True, True),
                ("esp32s31", 0, 1, 0, False, True),
                ("esp32p4", 1, 0, 1, True, True),
                ("esp32p4", 1, 0, 0, True, False),
                ("esp32s3", 1, 1, 0, True, True),
                ("esp32c3", 0, 1, 0, False, True),
            ):
                with self.subTest(chip=chip, psram=psram, remote=remote):
                    out = work / f"{chip}-{psram}-{remote}"
                    subprocess.run(["cmake", "-S", work, "-B", out, f"-DREPO={ROOT.as_posix()}",
                                    f"-DIDF_TARGET={chip}", f"-DCONFIG_SPIRAM={psram}",
                                    f"-DCONFIG_SOC_WIFI_SUPPORTED={native}",
                                    f"-DCONFIG_ESP_WIFI_REMOTE_ENABLED={remote}"], check=True,
                                   stdout=subprocess.DEVNULL)
                    flags = (out / "COMPILE_DEFINITIONS").read_text().split(";")
                    sources = (out / "SOURCES").read_text(encoding="utf-8").split(";")
                    self.assertEqual("BUS_WIFI=1" in flags, wifi)
                    self.assertEqual("BUS_CACHE=1" in flags, cache)
                    self.assertEqual((ROOT / "port/esp-idf/cache.c").as_posix() in sources, cache)
                    if cache:
                        deps = (out / "PRIVATE_DEPS").read_text().split(";")
                        self.assertTrue({"esp_mm", "esp_psram"}.issubset(deps))


if __name__ == "__main__":
    unittest.main()
